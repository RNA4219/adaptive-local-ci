#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "lci.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char **environ;
#endif

enum {
    LCI_RING_CAP = 16384
};

typedef enum {
    LCI_RUN_SKIP_OR_DONE = 0,
    LCI_RUN_PENDING,
    LCI_RUN_RUNNING
} lci_exec_state_t;

typedef struct {
    char *buf;
    size_t write_pos;
    size_t total_written;
} lci_ring16_t;

static void lci_ring_reset(lci_ring16_t *r, char *prealloc_buf) {
    r->buf = prealloc_buf ? prealloc_buf : (char *)malloc(LCI_RING_CAP);
    r->write_pos = 0;
    r->total_written = 0;
}

static void lci_ring_append(lci_ring16_t *r, const char *data, size_t len) {
    if (!r->buf || !data || len == 0) return;
    while (len > 0) {
        size_t chunk = LCI_RING_CAP - r->write_pos;
        if (chunk > len) chunk = len;
        memcpy(r->buf + r->write_pos, data, chunk);
        r->write_pos = (r->write_pos + chunk) % LCI_RING_CAP;
        r->total_written += chunk;
        data += chunk;
        len -= chunk;
    }
}

static const char *lci_ring_finalize_arena(lci_arena_t *a, lci_ring16_t *r, bool keep_buf, bool *out_wrapped) {
    if (out_wrapped) *out_wrapped = (r->total_written > LCI_RING_CAP);
    if (!r->buf) return "";
    size_t used = (r->total_written < LCI_RING_CAP) ? r->total_written : LCI_RING_CAP;
    char *raw = (char *)malloc(used + 1u);
    if (!raw) {
        if (!keep_buf) {
            free(r->buf);
            r->buf = NULL;
        }
        return "";
    }
    if (used > 0) {
        if (r->total_written <= LCI_RING_CAP) {
            memcpy(raw, r->buf, used);
        } else {
            size_t tail_part = LCI_RING_CAP - r->write_pos;
            memcpy(raw, r->buf + r->write_pos, tail_part);
            if (r->write_pos > 0) {
                memcpy(raw + tail_part, r->buf, r->write_pos);
            }
        }
    }
    if (!keep_buf) {
        free(r->buf);
        r->buf = NULL;
    }

    size_t nul_cnt = 0;
    for (size_t i = 0; i < used; i++) {
        if (raw[i] == '\0') nul_cnt++;
    }
    size_t out_len = used + nul_cnt;
    char *out = (char *)lci_arena_alloc(a, out_len + 1u);
    if (!out) {
        free(raw);
        return "";
    }
    size_t w = 0;
    for (size_t i = 0; i < used; i++) {
        if (raw[i] == '\0') {
            out[w++] = '\\';
            out[w++] = '0';
        } else {
            out[w++] = raw[i];
        }
    }
    out[w] = '\0';
    free(raw);
    return out;
}

static const char *lci_redact_single_secret(lci_arena_t *a, const char *src, const char *secret, bool ring_wrapped) {
    if (!src || !src[0] || !secret) return src;
    size_t slen = strlen(secret);
    if (slen < 4u) return src;

    size_t wrap_prefix_len = 0;
    if (ring_wrapped && slen >= 6u) {
        size_t src_len = strlen(src);
        for (size_t k = 1u; k + 6u <= slen; k++) {
            size_t suflen = slen - k;
            if (src_len >= suflen && memcmp(src, secret + k, suflen) == 0) {
                wrap_prefix_len = suflen;
                break;
            }
        }
    }
    if (wrap_prefix_len == 0 && strstr(src, secret) == NULL) return src;

    lci_buf_t b;
    lci_buf_init(&b, strlen(src) + 32u);
    const char *p = src;
    if (wrap_prefix_len > 0) {
        lci_buf_append_str(&b, "[REDACTED]");
        p += wrap_prefix_len;
    }
    for (;;) {
        const char *hit = strstr(p, secret);
        if (!hit) {
            lci_buf_append_str(&b, p);
            break;
        }
        if (hit > p) {
            lci_buf_append_bytes(&b, p, (size_t)(hit - p));
        }
        lci_buf_append_str(&b, "[REDACTED]");
        p = hit + slen;
    }
    const char *res = lci_arena_strdup(a, b.data ? b.data : "");
    lci_buf_free(&b);
    return res;
}

static int lci_cmp_secret_desc_len(const void *pa, const void *pb) {
    const char *sa = *(const char *const *)pa;
    const char *sb = *(const char *const *)pb;
    size_t la = strlen(sa);
    size_t lb = strlen(sb);
    if (la != lb) {
        return (lb > la) ? 1 : -1;
    }
    return strcmp(sa, sb);
}

static void lci_secret_vec_push(lci_arena_t *a, const char ***items, size_t *cnt, size_t *cap, const char *val) {
    if (!val || strlen(val) < 4u) return;
    for (size_t i = 0; i < *cnt; i++) {
        if (strcmp((*items)[i], val) == 0) return;
    }
    if (*cnt >= *cap) {
        size_t ncap = (*cap == 0) ? 16u : (*cap * 2u);
        const char **narr = (const char **)realloc(*items, ncap * sizeof(const char *));
        if (!narr) return;
        *items = narr;
        *cap = ncap;
    }
    (*items)[(*cnt)++] = lci_arena_strdup(a, val);
}

typedef struct {
    const char **items;
    size_t count;
} lci_secret_table_t;

static void lci_build_secret_table_arena(lci_arena_t *a, const lci_project_t *proj, lci_secret_table_t *out) {
    out->items = NULL;
    out->count = 0;
    const char **secrets = NULL;
    size_t scnt = 0, scap = 0;

    if (proj) {
        for (size_t t = 0; t < proj->task_count; t++) {
            const lci_task_def_t *td = &proj->tasks[t];
            for (size_t j = 0; j < td->env_input_count; j++) {
                const char *vn = td->env_inputs[j];
                if (!vn || !vn[0]) continue;
                const char *eq = strchr(vn, '=');
                if (eq && eq > vn) {
                    size_t nlen = (size_t)(eq - vn);
                    if (nlen < 256u) {
                        char nbuf[256];
                        memcpy(nbuf, vn, nlen);
                        nbuf[nlen] = '\0';
                        if (lci_is_secret_env_name(nbuf)) {
                            const char *lit_val = eq + 1;
                            if (strlen(lit_val) >= 4u) {
                                lci_secret_vec_push(a, &secrets, &scnt, &scap, lit_val);
                            }
                            const char *env_val = getenv(nbuf);
                            if (env_val && strlen(env_val) >= 4u) {
                                lci_secret_vec_push(a, &secrets, &scnt, &scap, env_val);
                            }
                        }
                    }
                } else if (lci_is_secret_env_name(vn)) {
                    const char *val = getenv(vn);
                    if (val && strlen(val) >= 4u) {
                        lci_secret_vec_push(a, &secrets, &scnt, &scap, val);
                    }
                }
            }
        }
    }
#ifdef _WIN32
    LPWCH env_blk = GetEnvironmentStringsW();
    if (env_blk) {
        const wchar_t *wp = env_blk;
        while (*wp) {
            size_t wlen = wcslen(wp);
            if (wp[0] != L'=') {
                int ulen = WideCharToMultiByte(CP_UTF8, 0, wp, -1, NULL, 0, NULL, NULL);
                if (ulen > 1 && ulen < 4096) {
                    char kv[4096];
                    if (WideCharToMultiByte(CP_UTF8, 0, wp, -1, kv, (int)sizeof(kv), NULL, NULL) > 0) {
                        char *eq = strchr(kv, '=');
                        if (eq && eq > kv) {
                            *eq = '\0';
                            const char *val = eq + 1;
                            if (lci_is_secret_env_name(kv) && strlen(val) >= 4u) {
                                lci_secret_vec_push(a, &secrets, &scnt, &scap, val);
                            }
                        }
                    }
                }
            }
            wp += wlen + 1u;
        }
        FreeEnvironmentStringsW(env_blk);
    }
#else
    if (environ) {
        for (char **ep = environ; *ep != NULL; ep++) {
            const char *eq = strchr(*ep, '=');
            if (eq && eq > *ep) {
                size_t klen = (size_t)(eq - *ep);
                if (klen < 256u) {
                    char key[256];
                    memcpy(key, *ep, klen);
                    key[klen] = '\0';
                    const char *val = eq + 1;
                    if (lci_is_secret_env_name(key) && strlen(val) >= 4u) {
                        lci_secret_vec_push(a, &secrets, &scnt, &scap, val);
                    }
                }
            }
        }
    }
#endif
    if (scnt > 1u) {
        qsort(secrets, scnt, sizeof(const char *), lci_cmp_secret_desc_len);
    }
    if (scnt > 0) {
        const char **arena_arr = (const char **)lci_arena_alloc(a, scnt * sizeof(const char *));
        if (arena_arr) {
            memcpy(arena_arr, secrets, scnt * sizeof(const char *));
            out->items = arena_arr;
            out->count = scnt;
        }
    }
    free(secrets);
}

static const char *lci_redact_secrets_with_table(lci_arena_t *a, const lci_secret_table_t *tbl, const char *text, bool ring_wrapped) {
    if (!text || !text[0] || !tbl || tbl->count == 0) return text ? text : "";
    const char *cur = text;
    for (size_t i = 0; i < tbl->count; i++) {
        cur = lci_redact_single_secret(a, cur, tbl->items[i], ring_wrapped);
    }
    return cur;
}

static void lci_resolve_workdir(const lci_project_t *proj, const lci_task_def_t *def, char *out, size_t cap) {
    const char *wd = def->workdir;
    const char *root = (proj->repo_root[0] != '\0') ? proj->repo_root : ".";
    if (!wd || wd[0] == '\0' || strcmp(wd, ".") == 0) {
        snprintf(out, cap, "%s", root);
        return;
    }
    bool is_abs = (wd[0] == '/' || wd[0] == '\\');
    if (!is_abs && isalpha((unsigned char)wd[0]) && wd[1] == ':') {
        is_abs = true;
    }
    if (is_abs) {
        snprintf(out, cap, "%s", wd);
    } else {
        snprintf(out, cap, "%s/%s", root, wd);
    }
}

static uint32_t lci_effective_timeout_ms(const lci_project_t *proj, const lci_plan_t *plan, const lci_task_def_t *def) {
    if (plan->timeout_override_ms > 0) return plan->timeout_override_ms;
    if (def->timeout_ms_override > 0) return def->timeout_ms_override;
    return proj->budgets.default_timeout_ms;
}

/* =========================================================================
 * Opt-In Dynamic File-Access Tracing (--trace-deps)
 * ========================================================================= */

static void lci_trace_prepare_pyhook(const lci_project_t *proj, char out_dir[640]) {
    out_dir[0] = '\0';
    if (!proj || !proj->state_local_dir[0]) return;
    snprintf(out_dir, 640u, "%s/tmp/lci_pytrace", proj->state_local_dir);
    if (!lci_mkdir_p(out_dir)) {
        out_dir[0] = '\0';
        return;
    }
    char sc_path[680];
    snprintf(sc_path, sizeof(sc_path), "%s/sitecustomize.py", out_dir);
    static const char py_hook_src[] =
        "import os, sys\n"
        "_out = os.environ.get('LCI_TRACE_OUT')\n"
        "_root = os.environ.get('LCI_REPO_ROOT')\n"
        "if _out and _root:\n"
        "    _root_abs = os.path.abspath(_root)\n"
        "    _root_n = os.path.normcase(_root_abs)\n"
        "    _seen = set()\n"
        "    try:\n"
        "        _fd = os.open(_out, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o666)\n"
        "    except OSError:\n"
        "        _fd = -1\n"
        "    if _fd >= 0:\n"
        "        def _lci_hook(ev, args):\n"
        "            if ev in ('open', 'os.listdir', 'os.scandir') and args:\n"
        "                p = args[0]\n"
        "                if isinstance(p, (str, bytes, os.PathLike)):\n"
        "                    try:\n"
        "                        ap = os.path.abspath(os.fsdecode(p))\n"
        "                        ap_n = os.path.normcase(ap)\n"
        "                        if ap_n.startswith(_root_n) and ap_n not in _seen:\n"
        "                            _seen.add(ap_n)\n"
        "                            rel = os.path.relpath(ap, _root_abs).replace('\\\\', '/')\n"
        "                            if not rel.startswith('..') and not rel.startswith('.git/') and not rel.startswith('.lci/'):\n"
        "                                os.write(_fd, (rel + '\\n').encode('utf-8', 'ignore'))\n"
        "                    except Exception:\n"
        "                        pass\n"
        "        sys.addaudithook(_lci_hook)\n";
    (void)lci_atomic_write_file(sc_path, py_hook_src, sizeof(py_hook_src) - 1u);
}

static void lci_trace_task_file_path(const lci_project_t *proj, size_t task_idx, char out_path[680]) {
    snprintf(out_path, 680u, "%s/tmp/trace_t%zu.txt", proj->state_local_dir, task_idx);
}

static bool lci_runner_path_in_mod(const char *rel, const char *mod_path) {
    if (!rel || !rel[0]) return false;
    if (!mod_path || !mod_path[0] || strcmp(mod_path, ".") == 0) return true;
    size_t ml = strlen(mod_path);
    while (ml > 0 && (mod_path[ml - 1u] == '/' || mod_path[ml - 1u] == '\\')) ml--;
    if (ml == 0) return true;
    for (size_t i = 0; i < ml; i++) {
        char a = rel[i] == '\\' ? '/' : rel[i];
        char b = mod_path[i] == '\\' ? '/' : mod_path[i];
        if (a != b) return false;
    }
    return rel[ml] == '\0' || rel[ml] == '/' || rel[ml] == '\\';
}

static int lci_runner_owner_module(const lci_project_t *proj, const char *rel) {
    int best = -1;
    size_t best_len = 0;
    for (size_t m = 0; m < proj->module_count; m++) {
        const char *mp = proj->modules[m].path ? proj->modules[m].path : ".";
        if (!lci_runner_path_in_mod(rel, mp)) continue;
        size_t score = (strcmp(mp, ".") == 0) ? 1u : (strlen(mp) + 2u);
        if (score > best_len) {
            best_len = score;
            best = (int)m;
        }
    }
    return best;
}

static void lci_trace_ingest_all(lci_arena_t *a, const lci_project_t *proj, lci_plan_t *plan) {
    if (!a || !proj || !plan || !plan->trace_deps || !proj->state_local_dir[0]) return;

    char obs_path[640];
    snprintf(obs_path, sizeof(obs_path), "%s/index/observed_deps.tsv", proj->state_local_dir);

    lci_buf_t merged;
    lci_buf_init(&merged, 1024u);
    size_t existing_len = 0;
    char *existing = lci_read_file_arena(a, obs_path, &existing_len);
    if (existing && existing_len > 0) {
        lci_buf_append_bytes(&merged, existing, existing_len);
        if (merged.len > 0 && merged.data[merged.len - 1u] != '\n') {
            lci_buf_append_char(&merged, '\n');
        }
    }

    bool any_new_edge = false;
    for (size_t i = 0; i < plan->item_count; i++) {
        lci_plan_item_t *item = &plan->items[i];
        if (!item->selected) continue;
        char tpath[680];
        lci_trace_task_file_path(proj, i, tpath);
        FILE *fp = lci_fopen_utf8(tpath, "rb");
        if (!fp) continue;
        int src_mod = proj->tasks[i].resolved_mod_idx;
        if (src_mod < 0 && proj->tasks[i].module_id) {
            src_mod = lci_project_find_module(proj, proj->tasks[i].module_id);
        }

        char line[1024];
        size_t fcnt = 0;
        while (fgets(line, (int)sizeof(line), fp)) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = '\0';
            const char *rel = line;
            if (strstr(line, "openat(") != NULL || strstr(line, "open(") != NULL) {
                const char *q1 = strchr(line, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                if (!q1 || !q2) continue;
                *(char *)q2 = '\0';
                const char *ap = q1 + 1;
                size_t rlen = strlen(proj->repo_root);
                if (strncmp(ap, proj->repo_root, rlen) == 0 && ap[rlen] == '/') {
                    rel = ap + rlen + 1u;
                } else {
                    continue;
                }
            }
            if (!rel[0] || strncmp(rel, ".git/", 5u) == 0 || strncmp(rel, ".lci/", 5u) == 0) continue;
            fcnt++;
            if (src_mod >= 0 && (size_t)src_mod < proj->module_count) {
                int owner = lci_runner_owner_module(proj, rel);
                if (owner >= 0 && owner != src_mod) {
                    const char *sm_id = proj->modules[src_mod].id;
                    const char *dm_id = proj->modules[owner].id;
                    if (sm_id && dm_id) {
                        char edge_line[320];
                        snprintf(edge_line, sizeof(edge_line), "%s\t%s\n", sm_id, dm_id);
                        if (!merged.data || strstr(merged.data, edge_line) == NULL) {
                            lci_buf_append_str(&merged, edge_line);
                            any_new_edge = true;
                        }
                    }
                }
            }
        }
        fclose(fp);
        item->observed_file_count = fcnt;
#ifdef _WIN32
        wchar_t wtpath[680];
        if (MultiByteToWideChar(CP_UTF8, 0, tpath, -1, wtpath, 680) > 0) DeleteFileW(wtpath);
#else
        unlink(tpath);
#endif
    }

    if (any_new_edge) {
        char idx_dir[640];
        snprintf(idx_dir, sizeof(idx_dir), "%s/index", proj->state_local_dir);
        (void)lci_mkdir_p(idx_dir);
        (void)lci_atomic_write_file(obs_path, merged.data, merged.len);
    }
    lci_buf_free(&merged);
}

typedef struct {
    bool active;
    size_t task_idx;
    double start_ms;
    uint32_t timeout_ms;
    char *ring_storage;
    lci_ring16_t ring;
#ifdef _WIN32
    HANDLE hProcess;
    HANDLE hJob;
    HANDLE hReadPipe;
    bool job_assigned;
#else
    pid_t pid;
    int read_fd;
#endif
} lci_worker_slot_t;

#ifdef _WIN32
static wchar_t *lci_utf8_to_wide_malloc(const char *s) {
    if (!s) return NULL;
    int needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *ws = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
    if (!ws) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, ws, needed) <= 0) {
        free(ws);
        return NULL;
    }
    return ws;
}

static bool lci_win32_drain_pipe(lci_worker_slot_t *slot) {
    if (!slot->hReadPipe || slot->hReadPipe == INVALID_HANDLE_VALUE) return false;
    char tmp[16384];
    bool had_io = false;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(slot->hReadPipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail == 0) break;
        DWORD to_read = avail < (DWORD)sizeof(tmp) ? avail : (DWORD)sizeof(tmp);
        DWORD got = 0;
        if (!ReadFile(slot->hReadPipe, tmp, to_read, &got, NULL) || got == 0) {
            break;
        }
        lci_ring_append(&slot->ring, tmp, (size_t)got);
        had_io = true;
    }
    return had_io;
}

typedef struct {
    char name[128];
    wchar_t wpath[1024];
    bool valid;
    bool has_resolved_exe;
    bool is_shell_script;
} lci_exe_cache_entry_t;

typedef struct {
    lci_exe_cache_entry_t slots[32];
    wchar_t *cached_root_wworkdir;
    wchar_t venv_scripts_wdir[1024];
    bool has_venv_scripts;
} lci_exe_cache_t;

static bool lci_runner_strieq_ascii(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool lci_can_spawn_direct_win32(const char *cmd, char *out_exe_tok, size_t exe_cap) {
    if (!cmd || !cmd[0]) return false;
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return false;

    size_t tok_len = 0;
    if (*p == '"') {
        const char *q = p + 1;
        while (*q && *q != '"') {
            if (*q == '\\' && q[1] == '"') return false;
            if (tok_len + 1u < exe_cap) out_exe_tok[tok_len++] = *q;
            q++;
        }
        if (*q != '"') return false;
    } else {
        const char *q = p;
        while (*q && *q != ' ' && *q != '\t') {
            if (*q == '"') return false;
            if (tok_len + 1u < exe_cap) out_exe_tok[tok_len++] = *q;
            q++;
        }
    }
    out_exe_tok[tok_len] = '\0';
    if (tok_len == 0) return false;

    static const char *const builtins[] = {
        "exit", "echo", "cd", "chdir", "set", "dir", "type", "copy", "xcopy",
        "move", "ren", "rename", "del", "erase", "mkdir", "md", "rmdir", "rd",
        "rem", "ver", "call", "start", "if", "for", "pushd", "popd", "mklink",
        "cls", "path", "title", "true", "false", "color", "assoc", "ftype",
        "prompt", "shift", "time", "date", "vol"
    };
    for (size_t b = 0; b < sizeof(builtins) / sizeof(builtins[0]); b++) {
        if (lci_runner_strieq_ascii(out_exe_tok, builtins[b])) return false;
    }
    if (tok_len >= 4u &&
        (lci_runner_strieq_ascii(out_exe_tok + tok_len - 4u, ".bat") ||
         lci_runner_strieq_ascii(out_exe_tok + tok_len - 4u, ".cmd"))) {
        return false;
    }

    /* Quote-aware lexer:
     * - Reject \r, \n, %, ! anywhere (cmd.exe variable expansion).
     * - Reject \" or "" anywhere to avoid cmd.exe vs UCRT escaping differentials.
     * - Outside double quotes: reject | & < > ^ ( ) ; ' */
    bool in_dq = false;
    for (const char *s = p; *s; s++) {
        char c = *s;
        if (c == '%' || c == '!' || c == '\r' || c == '\n') return false;
        if (c == '"') {
            if (s > p && (s[-1] == '\\' || s[-1] == '"')) return false;
            if (s[1] == '"') return false;
            in_dq = !in_dq;
            continue;
        }
        if (!in_dq) {
            if (c == '|' || c == '&' || c == '<' || c == '>' || c == '^' ||
                c == '(' || c == ')' || c == ';' || c == '\'') {
                return false;
            }
        }
    }
    return !in_dq;
}

static const wchar_t *lci_resolve_cached_exe_win32(lci_exe_cache_t *ec, const char *exe_tok, bool *out_force_shell) {
    *out_force_shell = false;
    if (!ec || !exe_tok || !exe_tok[0]) return NULL;
    /* Do not cache paths containing directory separators or drive colons (workdir-relative safety) */
    if (strpbrk(exe_tok, "/\\:") != NULL || strlen(exe_tok) >= 120u) {
        return NULL;
    }
    size_t idx = (size_t)(lci_fnv1a_str(exe_tok) & 31ULL);
    lci_exe_cache_entry_t *ent = &ec->slots[idx];
    if (ent->valid && strcmp(ent->name, exe_tok) == 0) {
        if (ent->is_shell_script) {
            *out_force_shell = true;
            return NULL;
        }
        return ent->has_resolved_exe ? ent->wpath : NULL;
    }

    memset(ent, 0, sizeof(*ent));
    snprintf(ent->name, sizeof(ent->name), "%s", exe_tok);
    ent->valid = true;

    wchar_t wtok[256];
    if (MultiByteToWideChar(CP_UTF8, 0, exe_tok, -1, wtok, 256) <= 0) {
        return NULL;
    }

    bool has_dot_exe = (strlen(exe_tok) >= 4u && lci_runner_strieq_ascii(exe_tok + strlen(exe_tok) - 4u, ".exe"));
    const wchar_t *search_dirs[2];
    size_t dir_cnt = 0;
    if (ec->has_venv_scripts && ec->venv_scripts_wdir[0] != L'\0') {
        search_dirs[dir_cnt++] = ec->venv_scripts_wdir;
    }
    search_dirs[dir_cnt++] = NULL;

    for (size_t di = 0; di < dir_cnt; di++) {
        const wchar_t *sdir = search_dirs[di];
        if (!has_dot_exe) {
            wchar_t wcmd_hit[1024], wbat_hit[1024], wexe_hit[1024];
            DWORD n_exe = SearchPathW(sdir, wtok, L".exe", 1024, wexe_hit, NULL);
            DWORD n_cmd = SearchPathW(sdir, wtok, L".cmd", 1024, wcmd_hit, NULL);
            DWORD n_bat = SearchPathW(sdir, wtok, L".bat", 1024, wbat_hit, NULL);
            if ((n_cmd > 0 || n_bat > 0) && n_exe == 0) {
                ent->is_shell_script = true;
                *out_force_shell = true;
                return NULL;
            }
            if (n_exe > 0 && n_exe < 1024 && n_cmd == 0 && n_bat == 0) {
                wcscpy(ent->wpath, wexe_hit);
                ent->has_resolved_exe = true;
                return ent->wpath;
            }
            /* If both .exe and .cmd/.bat exist in the same candidate directory, let cmd.exe apply PATHEXT precedence */
            if (n_cmd > 0 || n_bat > 0) {
                ent->is_shell_script = true;
                *out_force_shell = true;
                return NULL;
            }
        } else {
            DWORD n_exe = SearchPathW(sdir, wtok, NULL, 1024, ent->wpath, NULL);
            if (n_exe > 0 && n_exe < 1024) {
                ent->has_resolved_exe = true;
                return ent->wpath;
            }
        }
    }
    return NULL;
}

static wchar_t *lci_build_win32_child_env(
    const char *trace_out,
    const char *repo_root,
    const char *pytrace_dir,
    const wchar_t *venv_scripts_wdir
) {
    wchar_t *base = GetEnvironmentStringsW();
    if (!base) return NULL;

    bool has_trace = (trace_out != NULL && trace_out[0] != '\0');
    bool has_pytrace = (pytrace_dir != NULL && pytrace_dir[0] != '\0');
    bool has_venv = (venv_scripts_wdir != NULL && venv_scripts_wdir[0] != L'\0');

    /* Count existing chars and build updated UTF-16 double-NUL block */
    size_t cap = 32768u;
    size_t len = 0;
    wchar_t *out = (wchar_t *)malloc(cap * sizeof(wchar_t));
    if (!out) {
        FreeEnvironmentStringsW(base);
        return NULL;
    }

    wchar_t *existing_pypath = NULL;
    wchar_t *existing_path = NULL;
    for (const wchar_t *p = base; *p != L'\0'; ) {
        size_t slen = wcslen(p);
        bool skip = false;
        if (has_trace && (_wcsnicmp(p, L"LCI_TRACE_OUT=", 14) == 0 ||
                          _wcsnicmp(p, L"LCI_REPO_ROOT=", 14) == 0)) {
            skip = true;
        } else if (has_pytrace && _wcsnicmp(p, L"PYTHONPATH=", 11) == 0) {
            skip = true;
            free(existing_pypath);
            existing_pypath = (wchar_t *)malloc((slen - 11u + 1u) * sizeof(wchar_t));
            if (existing_pypath) wcscpy(existing_pypath, p + 11);
        } else if (has_venv && _wcsnicmp(p, L"PATH=", 5) == 0) {
            skip = true;
            free(existing_path);
            existing_path = (wchar_t *)malloc((slen - 5u + 1u) * sizeof(wchar_t));
            if (existing_path) wcscpy(existing_path, p + 5);
        }
        if (!skip) {
            while (len + slen + 2u >= cap) {
                cap *= 2u;
                wchar_t *no = (wchar_t *)realloc(out, cap * sizeof(wchar_t));
                if (!no) { free(existing_path); free(existing_pypath); free(out); FreeEnvironmentStringsW(base); return NULL; }
                out = no;
            }
            memcpy(out + len, p, (slen + 1u) * sizeof(wchar_t));
            len += slen + 1u;
        }
        p += slen + 1u;
    }
    FreeEnvironmentStringsW(base);

    if (has_venv) {
        size_t vlen = wcslen(venv_scripts_wdir);
        size_t plen = existing_path ? wcslen(existing_path) : 0u;
        size_t need = 5u + vlen + (plen > 0 ? (1u + plen) : 0u) + 2u;
        while (len + need >= cap) {
            cap *= 2u;
            wchar_t *no = (wchar_t *)realloc(out, cap * sizeof(wchar_t));
            if (!no) { free(existing_path); free(existing_pypath); free(out); return NULL; }
            out = no;
        }
        memcpy(out + len, L"Path=", 5u * sizeof(wchar_t));
        len += 5u;
        memcpy(out + len, venv_scripts_wdir, vlen * sizeof(wchar_t));
        len += vlen;
        if (plen > 0) {
            out[len++] = L';';
            memcpy(out + len, existing_path, plen * sizeof(wchar_t));
            len += plen;
        }
        out[len++] = L'\0';
    }
    free(existing_path);

    if (has_trace) {
        char kv1[720], kv2[720];
        snprintf(kv1, sizeof(kv1), "LCI_TRACE_OUT=%s", trace_out);
        snprintf(kv2, sizeof(kv2), "LCI_REPO_ROOT=%s", repo_root ? repo_root : ".");
        const char *kvs[2] = { kv1, kv2 };
        for (int i = 0; i < 2; i++) {
            wchar_t *wkv = lci_utf8_to_wide_malloc(kvs[i]);
            if (wkv) {
                size_t slen = wcslen(wkv);
                while (len + slen + 2u >= cap) {
                    cap *= 2u;
                    wchar_t *no = (wchar_t *)realloc(out, cap * sizeof(wchar_t));
                    if (!no) { free(wkv); free(existing_pypath); free(out); return NULL; }
                    out = no;
                }
                memcpy(out + len, wkv, (slen + 1u) * sizeof(wchar_t));
                len += slen + 1u;
                free(wkv);
            }
        }
    }

    if (has_pytrace) {
        wchar_t *wdir = lci_utf8_to_wide_malloc(pytrace_dir);
        if (wdir) {
            size_t dlen = wcslen(wdir);
            size_t elen = existing_pypath ? wcslen(existing_pypath) : 0u;
            size_t need = 11u + dlen + (elen > 0 ? (1u + elen) : 0u) + 2u;
            while (len + need >= cap) {
                cap *= 2u;
                wchar_t *no = (wchar_t *)realloc(out, cap * sizeof(wchar_t));
                if (!no) { free(wdir); free(existing_pypath); free(out); return NULL; }
                out = no;
            }
            memcpy(out + len, L"PYTHONPATH=", 11u * sizeof(wchar_t));
            len += 11u;
            memcpy(out + len, wdir, dlen * sizeof(wchar_t));
            len += dlen;
            if (elen > 0) {
                out[len++] = L';';
                memcpy(out + len, existing_pypath, elen * sizeof(wchar_t));
                len += elen;
            }
            out[len++] = L'\0';
            free(wdir);
        }
    }
    free(existing_pypath);
    out[len++] = L'\0';
    return out;
}

static bool lci_spawn_task(
    const lci_project_t *proj,
    const lci_plan_t *plan,
    lci_exe_cache_t *exe_cache,
    size_t task_idx,
    lci_worker_slot_t *slot
) {
    const lci_task_def_t *def = &proj->tasks[task_idx];
    const lci_plan_item_t *item = &plan->items[task_idx];
    const char *raw_cmd = (item->effective_command && item->effective_command[0] != '\0')
        ? item->effective_command
        : def->command;
    const char *cmd = (raw_cmd && raw_cmd[0] != '\0') ? raw_cmd : "exit 0";

    char exe_tok[256] = {0};
    bool try_direct = lci_can_spawn_direct_win32(cmd, exe_tok, sizeof(exe_tok));
    const wchar_t *resolved_app = NULL;
    if (try_direct) {
        bool force_shell = false;
        resolved_app = lci_resolve_cached_exe_win32(exe_cache, exe_tok, &force_shell);
        if (force_shell) {
            try_direct = false;
        }
    }

    char workdir[768];
    bool is_default_wd = (!def->workdir || def->workdir[0] == '\0' || strcmp(def->workdir, ".") == 0);
    wchar_t *wworkdir_owned = NULL;
    const wchar_t *wworkdir = NULL;
    if (is_default_wd && exe_cache && exe_cache->cached_root_wworkdir) {
        wworkdir = exe_cache->cached_root_wworkdir;
    } else {
        lci_resolve_workdir(proj, def, workdir, sizeof(workdir));
        wworkdir_owned = lci_utf8_to_wide_malloc(workdir);
        wworkdir = wworkdir_owned;
    }

    wchar_t *wenv = NULL;
    DWORD create_flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    bool want_trace = (plan->trace_deps && proj->state_local_dir[0] != '\0');
    bool want_venv = (exe_cache != NULL && exe_cache->has_venv_scripts);
    if (want_trace || want_venv) {
        char trace_out[680] = {0};
        char pytrace_dir[640] = {0};
        if (want_trace) {
            lci_trace_task_file_path(proj, task_idx, trace_out);
            snprintf(pytrace_dir, sizeof(pytrace_dir), "%s/tmp/lci_pytrace", proj->state_local_dir);
        }
        wenv = lci_build_win32_child_env(
            want_trace ? trace_out : NULL,
            proj->repo_root,
            want_trace ? pytrace_dir : NULL,
            want_venv ? exe_cache->venv_scripts_wdir : NULL
        );
        if (wenv) create_flags |= CREATE_UNICODE_ENVIRONMENT;
    }

    wchar_t *wdirect = try_direct ? lci_utf8_to_wide_malloc(cmd) : NULL;
    if (!wworkdir || (try_direct && !wdirect)) {
        free(wenv);
        free(wdirect);
        free(wworkdir_owned);
        return false;
    }

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hRead = NULL;
    HANDLE hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 65536)) {
        free(wenv);
        free(wdirect);
        free(wworkdir_owned);
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE hJob = CreateJobObjectW(NULL, NULL);
    if (hJob) {
        SetHandleInformation(hJob, HANDLE_FLAG_INHERIT, 0);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
        memset(&jeli, 0, sizeof(jeli));
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = NULL;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    BOOL ok = FALSE;
    if (wdirect) {
        ok = CreateProcessW(
            resolved_app,
            wdirect,
            NULL,
            NULL,
            TRUE,
            create_flags,
            wenv,
            wworkdir,
            &si,
            &pi
        );
    }
    if (!ok) {
        size_t cmd_len = strlen(cmd);
        size_t full_cap = cmd_len + 32u;
        char *full_cmd = (char *)malloc(full_cap);
        wchar_t *wcmd = NULL;
        if (full_cmd) {
            snprintf(full_cmd, full_cap, "cmd.exe /d /s /c \"%s\"", cmd);
            wcmd = lci_utf8_to_wide_malloc(full_cmd);
            free(full_cmd);
        }
        if (wcmd) {
            memset(&pi, 0, sizeof(pi));
            ok = CreateProcessW(
                NULL,
                wcmd,
                NULL,
                NULL,
                TRUE,
                create_flags,
                wenv,
                wworkdir,
                &si,
                &pi
            );
            free(wcmd);
        }
    }

    free(wenv);
    free(wdirect);
    free(wworkdir_owned);
    CloseHandle(hWrite);

    if (!ok) {
        CloseHandle(hRead);
        if (hJob) CloseHandle(hJob);
        return false;
    }

    bool assigned = false;
    if (hJob) {
        assigned = (AssignProcessToJobObject(hJob, pi.hProcess) != FALSE);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    char *saved_ring = slot->ring_storage;
    memset(slot, 0, sizeof(*slot));
    slot->ring_storage = saved_ring;
    slot->active = true;
    slot->task_idx = task_idx;
    slot->start_ms = lci_now_ms();
    slot->timeout_ms = lci_effective_timeout_ms(proj, plan, def);
    lci_ring_reset(&slot->ring, slot->ring_storage);
    slot->hProcess = pi.hProcess;
    slot->hJob = hJob;
    slot->hReadPipe = hRead;
    slot->job_assigned = assigned;
    return true;
}

static void lci_collect_win32_metrics(lci_worker_slot_t *slot, lci_plan_item_t *item) {
    FILETIME ft_create, ft_exit, ft_kernel, ft_user;
    if (GetProcessTimes(slot->hProcess, &ft_create, &ft_exit, &ft_kernel, &ft_user)) {
        ULARGE_INTEGER k, u;
        k.LowPart = ft_kernel.dwLowDateTime;
        k.HighPart = ft_kernel.dwHighDateTime;
        u.LowPart = ft_user.dwLowDateTime;
        u.HighPart = ft_user.dwHighDateTime;
        item->cpu_ms = (double)(k.QuadPart + u.QuadPart) / 10000.0;
    }
    if (slot->hJob && slot->job_assigned) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
        memset(&jeli, 0, sizeof(jeli));
        DWORD ret_len = 0;
        if (QueryInformationJobObject(slot->hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli), &ret_len)) {
            item->peak_ram_mb = (double)jeli.PeakJobMemoryUsed / (1024.0 * 1024.0);
        }
    }
}
#else
typedef struct {
    int dummy;
} lci_exe_cache_t;

static bool lci_posix_drain_fd(lci_worker_slot_t *slot) {
    if (slot->read_fd < 0) return false;
    char tmp[16384];
    bool had_io = false;
    for (;;) {
        ssize_t n = read(slot->read_fd, tmp, sizeof(tmp));
        if (n > 0) {
            lci_ring_append(&slot->ring, tmp, (size_t)n);
            had_io = true;
        } else {
            break;
        }
    }
    return had_io;
}

static bool lci_spawn_task(
    const lci_project_t *proj,
    const lci_plan_t *plan,
    lci_exe_cache_t *exe_cache,
    size_t task_idx,
    lci_worker_slot_t *slot
) {
    (void)exe_cache;
    const lci_task_def_t *def = &proj->tasks[task_idx];
    const lci_plan_item_t *item = &plan->items[task_idx];
    const char *raw_cmd = (item->effective_command && item->effective_command[0] != '\0')
        ? item->effective_command
        : def->command;
    const char *cmd = (raw_cmd && raw_cmd[0] != '\0') ? raw_cmd : "exit 0";

    char workdir[768];
    lci_resolve_workdir(proj, def, workdir, sizeof(workdir));

    char trace_out[680] = {0};
    char pytrace_dir[640] = {0};
    if (plan->trace_deps && proj->state_local_dir[0]) {
        lci_trace_task_file_path(proj, task_idx, trace_out);
        snprintf(pytrace_dir, sizeof(pytrace_dir), "%s/tmp/lci_pytrace", proj->state_local_dir);
    }

    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    fcntl(pipefd[0], F_SETFL, fcntl(pipefd[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        setpgid(0, 0);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        {
            const char *roots[2] = { workdir, proj->repo_root };
            const char *vsubs[2] = { ".venv/bin", "venv/bin" };
            bool found_vbin = false;
            for (size_t ri = 0; ri < 2u && !found_vbin; ri++) {
                if (!roots[ri] || !roots[ri][0]) continue;
                for (size_t si = 0; si < 2u; si++) {
                    char vbin[1024];
                    snprintf(vbin, sizeof(vbin), "%s/%s", roots[ri], vsubs[si]);
                    struct stat vst;
                    if (stat(vbin, &vst) == 0 && S_ISDIR(vst.st_mode)) {
                        const char *old_path = getenv("PATH");
                        size_t plen = strlen(vbin) + (old_path ? strlen(old_path) : 0u) + 4u;
                        char *new_path = (char *)malloc(plen);
                        if (new_path) {
                            if (old_path && old_path[0]) {
                                snprintf(new_path, plen, "%s:%s", vbin, old_path);
                            } else {
                                snprintf(new_path, plen, "%s", vbin);
                            }
                            setenv("PATH", new_path, 1);
                            free(new_path);
                        }
                        found_vbin = true;
                        break;
                    }
                }
            }
        }
        if (trace_out[0]) {
            setenv("LCI_TRACE_OUT", trace_out, 1);
            setenv("LCI_REPO_ROOT", proj->repo_root, 1);
            const char *old_pp = getenv("PYTHONPATH");
            if (old_pp && old_pp[0]) {
                char new_pp[2048];
                snprintf(new_pp, sizeof(new_pp), "%s:%s", pytrace_dir, old_pp);
                setenv("PYTHONPATH", new_pp, 1);
            } else {
                setenv("PYTHONPATH", pytrace_dir, 1);
            }
        }
        if (chdir(workdir) != 0) {
            _exit(126);
        }
#ifdef __linux__
        if (trace_out[0] && strstr(cmd, "python") == NULL && strstr(cmd, "pytest") == NULL &&
            access("/usr/bin/strace", X_OK) == 0) {
            execl("/usr/bin/strace", "strace", "-f", "-q", "-e", "trace=openat,open", "-o", trace_out,
                  "--", "/bin/sh", "-c", cmd, (char *)NULL);
        }
#endif
        execle("/bin/sh", "sh", "-c", cmd, (char *)NULL, environ);
        _exit(127);
    }

    setpgid(pid, pid);
    close(pipefd[1]);

    char *saved_ring = slot->ring_storage;
    memset(slot, 0, sizeof(*slot));
    slot->ring_storage = saved_ring;
    slot->active = true;
    slot->task_idx = task_idx;
    slot->start_ms = lci_now_ms();
    slot->timeout_ms = lci_effective_timeout_ms(proj, plan, def);
    lci_ring_reset(&slot->ring, slot->ring_storage);
    slot->pid = pid;
    slot->read_fd = pipefd[0];
    return true;
}

static void lci_close_posix_slot(lci_arena_t *a, const lci_secret_table_t *sec_tbl, lci_worker_slot_t *slot, lci_plan_item_t *item) {
    (void)lci_posix_drain_fd(slot);
    bool wrapped = false;
    const char *raw_tail = lci_ring_finalize_arena(a, &slot->ring, slot->ring_storage != NULL, &wrapped);
    item->output_tail = lci_redact_secrets_with_table(a, sec_tbl, raw_tail, wrapped);
    if (slot->read_fd >= 0) close(slot->read_fd);
    slot->active = false;
}
#endif

#ifdef _WIN32
static bool lci_runner_heap_higher(const lci_project_t *proj, const lci_plan_t *plan, size_t a_idx, size_t b_idx) {
    int64_t pa = plan->items[a_idx].priority_score;
    int64_t pb = plan->items[b_idx].priority_score;
    if (pa != pb) {
        return pa > pb;
    }
    const char *ida = proj->tasks[a_idx].id ? proj->tasks[a_idx].id : "";
    const char *idb = proj->tasks[b_idx].id ? proj->tasks[b_idx].id : "";
    return strcmp(ida, idb) < 0;
}

static void lci_runner_heap_push(const lci_project_t *proj, const lci_plan_t *plan, size_t *heap, size_t *heap_len, size_t val) {
    size_t idx = (*heap_len)++;
    heap[idx] = val;
    while (idx > 0) {
        size_t parent = (idx - 1u) / 2u;
        if (lci_runner_heap_higher(proj, plan, heap[idx], heap[parent])) {
            size_t tmp = heap[idx];
            heap[idx] = heap[parent];
            heap[parent] = tmp;
            idx = parent;
        } else {
            break;
        }
    }
}

static size_t lci_runner_heap_pop(const lci_project_t *proj, const lci_plan_t *plan, size_t *heap, size_t *heap_len) {
    size_t top = heap[0];
    size_t last = heap[--(*heap_len)];
    if (*heap_len > 0) {
        heap[0] = last;
        size_t idx = 0;
        for (;;) {
            size_t left = idx * 2u + 1u;
            size_t right = idx * 2u + 2u;
            size_t best = idx;
            if (left < *heap_len && lci_runner_heap_higher(proj, plan, heap[left], heap[best])) {
                best = left;
            }
            if (right < *heap_len && lci_runner_heap_higher(proj, plan, heap[right], heap[best])) {
                best = right;
            }
            if (best == idx) break;
            size_t tmp = heap[idx];
            heap[idx] = heap[best];
            heap[best] = tmp;
            idx = best;
        }
    }
    return top;
}

typedef struct {
    lci_arena_t *arena;
    const lci_project_t *proj;
    lci_plan_t *plan;
    const lci_secret_table_t *sec_tbl;
    const lci_exe_cache_t *seed_exe_cache;
    lci_worker_slot_t *slots;
    size_t max_slots;
    uint64_t ram_cap_mb;
    uint32_t io_poll_ms;
    double run_t0;
    bool allow_flake_retry;

    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
    HANDLE hAbortEvent;

    bool slot_reserved[128];
    size_t slot_task_idx[128];

    lci_exec_state_t *states;
    size_t *rem_deps;
    size_t *dep_offsets;
    size_t *dep_targets;

    size_t *ready_heap;
    size_t ready_len;
    size_t *defer_scratch;
    size_t *bfs_q;

    size_t pending_count;
    size_t running_count;
    uint64_t active_ram_mb;
    bool abort_requested;
} lci_mt_sched_t;

typedef struct {
    lci_mt_sched_t *sched;
    size_t slot_id;
} lci_mt_worker_arg_t;

static bool lci_mt_mutex_conflict_locked(const lci_mt_sched_t *sched, size_t task_idx) {
    const char *res = sched->proj->tasks[task_idx].exclusive_resource;
    if (!res || res[0] == '\0') return false;
    for (size_t s = 0; s < sched->max_slots; s++) {
        if (!sched->slot_reserved[s]) continue;
        const char *other = sched->proj->tasks[sched->slot_task_idx[s]].exclusive_resource;
        if (other && strcmp(res, other) == 0) {
            return true;
        }
    }
    return false;
}

static void lci_mt_block_dependents_locked(lci_mt_sched_t *sched, size_t failed_tidx) {
    size_t qh = 0, qt = 0;
    sched->bfs_q[qt++] = failed_tidx;
    while (qh < qt) {
        size_t u = sched->bfs_q[qh++];
        for (size_t e = sched->dep_offsets[u]; e < sched->dep_offsets[u + 1u]; e++) {
            size_t v = sched->dep_targets[e];
            if (sched->states[v] == LCI_RUN_PENDING) {
                sched->plan->items[v].status = LCI_STATUS_BLOCKED;
                sched->plan->items[v].failure_reason = "upstream_dependency_failed";
                sched->states[v] = LCI_RUN_SKIP_OR_DONE;
                if (sched->pending_count > 0) {
                    sched->pending_count--;
                }
                sched->bfs_q[qt++] = v;
            }
        }
    }
}

static void lci_mt_propagate_failure_locked(lci_mt_sched_t *sched, size_t failed_tidx) {
    lci_mt_block_dependents_locked(sched, failed_tidx);
    if (!sched->plan->has_first_failure) {
        sched->plan->has_first_failure = true;
        sched->plan->first_failure_ms = lci_now_ms() - sched->run_t0;
    }
    if (sched->plan->fail_fast && !sched->abort_requested) {
        sched->abort_requested = true;
        if (sched->hAbortEvent) {
            SetEvent(sched->hAbortEvent);
        }
    }
}

static DWORD WINAPI lci_mt_runner_worker(LPVOID param) {
    lci_mt_worker_arg_t *warg = (lci_mt_worker_arg_t *)param;
    lci_mt_sched_t *sched = warg->sched;
    size_t slot_id = warg->slot_id;
    lci_worker_slot_t *slot = &sched->slots[slot_id];
    lci_exe_cache_t local_exe = *sched->seed_exe_cache;

    for (;;) {
        size_t chosen = SIZE_MAX;

        EnterCriticalSection(&sched->cs);
        for (;;) {
            if (sched->abort_requested) {
                break;
            }
            size_t defer_cnt = 0;
            while (sched->ready_len > 0) {
                size_t cand = lci_runner_heap_pop(sched->proj, sched->plan, sched->ready_heap, &sched->ready_len);
                if (sched->states[cand] != LCI_RUN_PENDING) {
                    continue;
                }
                bool conflict = lci_mt_mutex_conflict_locked(sched, cand);
                uint64_t task_ram = sched->proj->tasks[cand].est_ram_mb;
                bool ram_blocked = (sched->running_count > 0 &&
                                    sched->ram_cap_mb > 0 &&
                                    sched->active_ram_mb + task_ram > sched->ram_cap_mb);
                if (!conflict && !ram_blocked) {
                    chosen = cand;
                    break;
                }
                sched->defer_scratch[defer_cnt++] = cand;
            }
            for (size_t d = 0; d < defer_cnt; d++) {
                lci_runner_heap_push(sched->proj, sched->plan, sched->ready_heap, &sched->ready_len, sched->defer_scratch[d]);
            }

            if (chosen != SIZE_MAX) {
                sched->states[chosen] = LCI_RUN_RUNNING;
                if (sched->pending_count > 0) sched->pending_count--;
                sched->running_count++;
                sched->active_ram_mb += sched->proj->tasks[chosen].est_ram_mb;
                sched->slot_reserved[slot_id] = true;
                sched->slot_task_idx[slot_id] = chosen;
                break;
            }

            if (sched->pending_count == 0) {
                break;
            }
            if (sched->running_count == 0) {
                for (size_t i = 0; i < sched->plan->item_count; i++) {
                    if (sched->states[i] == LCI_RUN_PENDING) {
                        sched->plan->items[i].status = LCI_STATUS_BLOCKED;
                        sched->plan->items[i].failure_reason = "scheduler_deadlock_blocked";
                        sched->states[i] = LCI_RUN_SKIP_OR_DONE;
                        if (sched->pending_count > 0) sched->pending_count--;
                    }
                }
                WakeAllConditionVariable(&sched->cv);
                break;
            }
            SleepConditionVariableCS(&sched->cv, &sched->cs, INFINITE);
        }
        LeaveCriticalSection(&sched->cs);

        if (chosen == SIZE_MAX) {
            return 0;
        }

        uint64_t chosen_ram = sched->proj->tasks[chosen].est_ram_mb;
        lci_plan_item_t *item = &sched->plan->items[chosen];

        if (!lci_spawn_task(sched->proj, sched->plan, &local_exe, chosen, slot)) {
            EnterCriticalSection(&sched->cs);
            item->status = LCI_STATUS_FAILED;
            item->exit_code = 127;
            item->failure_reason = "process_spawn_failed";
            sched->states[chosen] = LCI_RUN_SKIP_OR_DONE;
            sched->slot_reserved[slot_id] = false;
            if (sched->running_count > 0) sched->running_count--;
            if (sched->active_ram_mb >= chosen_ram) sched->active_ram_mb -= chosen_ram;
            else sched->active_ram_mb = 0;
            lci_mt_propagate_failure_locked(sched, chosen);
            WakeAllConditionVariable(&sched->cv);
            LeaveCriticalSection(&sched->cs);
            continue;
        }

        int finish_kind = 0; /* 0 = exited, 1 = timed_out, 2 = aborted */
        DWORD child_ec = 1;
        for (;;) {
            bool had_io = lci_win32_drain_pipe(slot);
            if (WaitForSingleObject(slot->hProcess, 0) == WAIT_OBJECT_0) {
                GetExitCodeProcess(slot->hProcess, &child_ec);
                finish_kind = 0;
                break;
            }
            if (sched->hAbortEvent && WaitForSingleObject(sched->hAbortEvent, 0) == WAIT_OBJECT_0) {
                if (slot->hJob && slot->job_assigned) {
                    TerminateJobObject(slot->hJob, 130);
                } else {
                    TerminateProcess(slot->hProcess, 130);
                }
                WaitForSingleObject(slot->hProcess, 200);
                finish_kind = 2;
                break;
            }
            double now_ms = lci_now_ms();
            double elapsed = now_ms - slot->start_ms;
            if (slot->timeout_ms > 0 && elapsed >= (double)slot->timeout_ms) {
                if (slot->hJob && slot->job_assigned) {
                    TerminateJobObject(slot->hJob, 124);
                } else {
                    TerminateProcess(slot->hProcess, 124);
                }
                WaitForSingleObject(slot->hProcess, 200);
                finish_kind = 1;
                break;
            }

            DWORD wait_ms = had_io ? 1u : (DWORD)sched->io_poll_ms;
            if (slot->timeout_ms > 0) {
                double rem = (double)slot->timeout_ms - elapsed;
                DWORD rem_dw = (rem <= 0.0) ? 0u : (DWORD)(rem + 0.999);
                if (rem_dw < wait_ms) wait_ms = rem_dw;
            }
            if (wait_ms > 0u) {
                if (sched->hAbortEvent) {
                    HANDLE wh[2] = { slot->hProcess, sched->hAbortEvent };
                    (void)WaitForMultipleObjects(2u, wh, FALSE, wait_ms);
                } else {
                    (void)WaitForSingleObject(slot->hProcess, wait_ms);
                }
            }
        }

        /* Drain final pipe bytes, collect Job/Process metrics, and close Win32 handles in parallel outside lock */
        (void)lci_win32_drain_pipe(slot);
        double wall_ms = lci_now_ms() - slot->start_ms;
        lci_collect_win32_metrics(slot, item);
        if (slot->hReadPipe) CloseHandle(slot->hReadPipe);
        if (slot->hProcess) CloseHandle(slot->hProcess);
        if (slot->hJob) CloseHandle(slot->hJob);
        slot->active = false;

        /* Finalize arena strings, redact secrets, and update Kahn scheduler under lock */
        EnterCriticalSection(&sched->cs);
        bool wrapped = false;
        const char *raw_tail = lci_ring_finalize_arena(sched->arena, &slot->ring, slot->ring_storage != NULL, &wrapped);
        item->output_tail = lci_redact_secrets_with_table(sched->arena, sched->sec_tbl, raw_tail, wrapped);
        item->wall_ms = wall_ms;

        sched->slot_reserved[slot_id] = false;
        if (sched->running_count > 0) sched->running_count--;
        if (sched->active_ram_mb >= chosen_ram) sched->active_ram_mb -= chosen_ram;
        else sched->active_ram_mb = 0;

        if (finish_kind == 0) {
            item->exit_code = (int)child_ec;
            if (child_ec == 0) {
                item->status = LCI_STATUS_PASSED;
                item->failure_reason = NULL;
                sched->states[chosen] = LCI_RUN_SKIP_OR_DONE;
                for (size_t e = sched->dep_offsets[chosen]; e < sched->dep_offsets[chosen + 1u]; e++) {
                    size_t v = sched->dep_targets[e];
                    if (sched->states[v] == LCI_RUN_PENDING && sched->rem_deps[v] > 0) {
                        sched->rem_deps[v]--;
                        if (sched->rem_deps[v] == 0) {
                            lci_runner_heap_push(sched->proj, sched->plan, sched->ready_heap, &sched->ready_len, v);
                        }
                    }
                }
            } else if (sched->plan->mode == LCI_MODE_ADAPTIVE &&
                       item->flaky_candidate &&
                       !item->flaky_retried &&
                       !sched->abort_requested &&
                       sched->allow_flake_retry) {
                item->flaky_retried = true;
                sched->states[chosen] = LCI_RUN_PENDING;
                sched->pending_count++;
                lci_runner_heap_push(sched->proj, sched->plan, sched->ready_heap, &sched->ready_len, chosen);
            } else {
                item->status = LCI_STATUS_FAILED;
                item->failure_reason = "non_zero_exit";
                sched->states[chosen] = LCI_RUN_SKIP_OR_DONE;
                lci_mt_propagate_failure_locked(sched, chosen);
            }
        } else if (finish_kind == 1) {
            item->exit_code = 124;
            item->status = LCI_STATUS_TIMED_OUT;
            item->failure_reason = "task_timeout_exceeded";
            sched->states[chosen] = LCI_RUN_SKIP_OR_DONE;
            lci_mt_propagate_failure_locked(sched, chosen);
        } else {
            item->exit_code = 130;
            item->status = LCI_STATUS_CANCELLED;
            item->failure_reason = "fail_fast_aborted";
            sched->states[chosen] = LCI_RUN_SKIP_OR_DONE;
            lci_mt_block_dependents_locked(sched, chosen);
        }

        WakeAllConditionVariable(&sched->cv);
        LeaveCriticalSection(&sched->cs);
    }
}
#endif

static bool lci_task_deps_satisfied(const lci_project_t *proj, const lci_plan_t *plan, const lci_exec_state_t *states, size_t task_idx, bool *out_blocked) {
    *out_blocked = false;
    const lci_task_def_t *def = &proj->tasks[task_idx];
    for (size_t d = 0; d < def->dep_count; d++) {
        int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
        if (u < 0 || (size_t)u >= plan->item_count) {
            *out_blocked = true;
            return false;
        }
        lci_status_t ust = plan->items[u].status;
        if (ust == LCI_STATUS_FAILED || ust == LCI_STATUS_TIMED_OUT ||
            ust == LCI_STATUS_CANCELLED || ust == LCI_STATUS_BLOCKED ||
            ust == LCI_STATUS_UNSUPPORTED) {
            *out_blocked = true;
            return false;
        }
        if (!plan->items[u].selected) {
            *out_blocked = true;
            return false;
        }
        if (states[u] != LCI_RUN_SKIP_OR_DONE) {
            return false;
        }
        if (ust != LCI_STATUS_PASSED && ust != LCI_STATUS_CACHED) {
            *out_blocked = true;
            return false;
        }
    }
    return true;
}

#if !defined(_WIN32)
static void lci_record_failure_event(lci_plan_t *plan, double run_t0, bool *abort_requested) {
    if (!plan->has_first_failure) {
        plan->has_first_failure = true;
        plan->first_failure_ms = lci_now_ms() - run_t0;
    }
    if (plan->fail_fast) {
        *abort_requested = true;
    }
}

static void lci_handle_child_exit(
    lci_plan_t *plan,
    lci_exec_state_t *states,
    size_t tidx,
    int ec,
    double run_t0,
    size_t *pending_count,
    bool *abort_requested
) {
    lci_plan_item_t *item = &plan->items[tidx];
    if (ec == 0) {
        item->status = LCI_STATUS_PASSED;
        item->failure_reason = NULL;
        states[tidx] = LCI_RUN_SKIP_OR_DONE;
    } else if (plan->mode == LCI_MODE_ADAPTIVE &&
               item->flaky_candidate &&
               !item->flaky_retried &&
               !*abort_requested &&
               getenv("LCI_ALLOW_FLAKE_RETRY") != NULL &&
               strcmp(getenv("LCI_ALLOW_FLAKE_RETRY"), "1") == 0) {
        item->flaky_retried = true;
        states[tidx] = LCI_RUN_PENDING;
        (*pending_count)++;
    } else {
        item->status = LCI_STATUS_FAILED;
        item->failure_reason = "non_zero_exit";
        states[tidx] = LCI_RUN_SKIP_OR_DONE;
        lci_record_failure_event(plan, run_t0, abort_requested);
    }
}

static bool lci_mutex_conflict(const lci_project_t *proj, const lci_worker_slot_t *slots, size_t max_slots, size_t task_idx) {
    const char *res = proj->tasks[task_idx].exclusive_resource;
    if (!res || res[0] == '\0') return false;
    for (size_t s = 0; s < max_slots; s++) {
        if (!slots[s].active) continue;
        const char *other = proj->tasks[slots[s].task_idx].exclusive_resource;
        if (other && strcmp(res, other) == 0) {
            return true;
        }
    }
    return false;
}
#endif

static uint32_t lci_get_io_poll_ms(void) {
    return 4u;
}

lci_exit_code_t lci_runner_execute(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    const lci_delta_t *delta,
    lci_plan_t *plan,
    int effective_jobs
) {
    if (!a || !proj || !delta || !plan) {
        return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    }

    double run_t0 = lci_now_ms();

    /* Hard safety boundaries */
    if (plan->mode == LCI_MODE_PLAN_ONLY) {
        plan->execution_wall_ms = 0.0;
        plan->journal_commit_ms = 0.0;
        plan->total_wall_ms = plan->change_detect_ms + plan->impact_and_select_ms + plan->dag_plan_ms;
        return LCI_EXIT_OK;
    }

    if (plan->has_cycle || plan->disk_breaker_tripped) {
        plan->execution_wall_ms = 0.0;
        plan->total_wall_ms = plan->change_detect_ms + plan->impact_and_select_ms + plan->dag_plan_ms;
        return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
    }

    if (!proj->trusted) {
        for (size_t i = 0; i < plan->item_count; i++) {
            if (plan->items[i].selected && plan->items[i].status != LCI_STATUS_CACHED) {
                plan->items[i].status = LCI_STATUS_BLOCKED;
                plan->items[i].failure_reason = "untrusted_repository_config";
            }
        }
        plan->execution_wall_ms = 0.0;
        plan->total_wall_ms = plan->change_detect_ms + plan->impact_and_select_ms + plan->dag_plan_ms;
        return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
    }

    size_t n = plan->item_count;
    size_t n_alloc = (n > 0) ? n : 1;
    lci_exec_state_t *states = lci_arena_alloc(a, n_alloc * sizeof(lci_exec_state_t));
    if (!states) return LCI_EXIT_USAGE_OR_CONFIG_ERROR;

    size_t pending_count = 0;
    for (size_t i = 0; i < n; i++) {
        lci_plan_item_t *item = &plan->items[i];
        if (!item->selected ||
            item->status == LCI_STATUS_CACHED ||
            item->status == LCI_STATUS_SKIPPED ||
            item->status == LCI_STATUS_UNSUPPORTED ||
            item->status == LCI_STATUS_BLOCKED) {
            states[i] = LCI_RUN_SKIP_OR_DONE;
        } else {
            states[i] = LCI_RUN_PENDING;
            pending_count++;
        }
    }

    const bool had_pending_work = (pending_count > 0);
    char pre_sha[65];
    memset(pre_sha, 0, sizeof(pre_sha));
    if (had_pending_work && plan->trace_deps) {
        char pytrace_dir[640];
        lci_trace_prepare_pyhook(proj, pytrace_dir);
    }

    if (had_pending_work) {
        /* Pre-Run TOCTOU Snapshot (reuses freshly hashed module trees from lci_build_plan + parallelizes any remaining active modules) */
        lci_compute_active_input_snapshot_ex(a, host, proj, delta, plan->active_modules, false, pre_sha);
    }

    size_t max_slots = (effective_jobs > 0) ? (size_t)effective_jobs : 1;
    if (max_slots > 128) max_slots = 128;
    if (pending_count > 0 && max_slots > pending_count) {
        max_slots = pending_count;
    }
    lci_worker_slot_t *slots = lci_arena_alloc(a, max_slots * sizeof(lci_worker_slot_t));
    if (!slots) return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    memset(slots, 0, max_slots * sizeof(lci_worker_slot_t));

    lci_secret_table_t sec_tbl;
    memset(&sec_tbl, 0, sizeof(sec_tbl));
    if (had_pending_work) {
        lci_build_secret_table_arena(a, proj, &sec_tbl);
    }

    lci_exe_cache_t exe_cache;
    memset(&exe_cache, 0, sizeof(exe_cache));
    if (had_pending_work) {
        for (size_t s = 0; s < max_slots; s++) {
            slots[s].ring_storage = (char *)lci_arena_alloc(a, LCI_RING_CAP);
        }
#ifdef _WIN32
        const char *root_wd = (proj->repo_root[0] != '\0') ? proj->repo_root : ".";
        exe_cache.cached_root_wworkdir = lci_utf8_to_wide_malloc(root_wd);
        {
            static const char *const vrels[2] = { ".venv/Scripts", "venv/Scripts" };
            for (size_t vi = 0; vi < 2u; vi++) {
                char vcand[1024];
                snprintf(vcand, sizeof(vcand), "%s/%s", root_wd, vrels[vi]);
                if (lci_dir_exists(vcand)) {
                    for (size_t ci = 0; vcand[ci] != '\0'; ci++) {
                        if (vcand[ci] == '/') vcand[ci] = '\\';
                    }
                    if (MultiByteToWideChar(CP_UTF8, 0, vcand, -1, exe_cache.venv_scripts_wdir, 1024) > 0) {
                        exe_cache.has_venv_scripts = true;
                    }
                    break;
                }
            }
        }
#endif
    }
    uint32_t io_poll_ms = lci_get_io_poll_ms();
    uint64_t ram_cap_mb = proj->budgets.max_ram_mb;
    if (host && host->avail_ram_mb > 0 && (ram_cap_mb == 0 || host->avail_ram_mb < ram_cap_mb)) {
        ram_cap_mb = host->avail_ram_mb;
    }

#ifdef _WIN32
    {
        /* Prevent child tasks from inheriting lci's own parent-orchestrator stdio pipes */
        HANDLE std_h[3] = {
            GetStdHandle(STD_INPUT_HANDLE),
            GetStdHandle(STD_OUTPUT_HANDLE),
            GetStdHandle(STD_ERROR_HANDLE)
        };
        for (int k = 0; k < 3; k++) {
            if (std_h[k] && std_h[k] != INVALID_HANDLE_VALUE) {
                SetHandleInformation(std_h[k], HANDLE_FLAG_INHERIT, 0);
            }
        }
    }

    if (pending_count > 0) {
        /* 1. Pre-propagate any already-blocked/unsupported upstream dependencies in topological order */
        for (size_t ord = 0; ord < plan->selected_count; ord++) {
            size_t ti = plan->topo_order[ord];
            if (states[ti] != LCI_RUN_PENDING) continue;
            bool is_blocked = false;
            (void)lci_task_deps_satisfied(proj, plan, states, ti, &is_blocked);
            if (is_blocked) {
                plan->items[ti].status = LCI_STATUS_BLOCKED;
                plan->items[ti].failure_reason = "upstream_dependency_failed";
                states[ti] = LCI_RUN_SKIP_OR_DONE;
                pending_count--;
            }
        }
    }

    if (pending_count > 0) {
        /* 2. Pre-warm executable SearchPathW cache once on main thread before fanning out worker threads */
        for (size_t i = 0; i < n; i++) {
            if (states[i] != LCI_RUN_PENDING) continue;
            const char *rcmd = (plan->items[i].effective_command && plan->items[i].effective_command[0])
                ? plan->items[i].effective_command
                : proj->tasks[i].command;
            const char *cmd = (rcmd && rcmd[0]) ? rcmd : "exit 0";
            char exe_tok[256] = {0};
            if (lci_can_spawn_direct_win32(cmd, exe_tok, sizeof(exe_tok))) {
                bool dummy_shell = false;
                (void)lci_resolve_cached_exe_win32(&exe_cache, exe_tok, &dummy_shell);
            }
        }

        /* 3. Build deduplicated CSR dependency graph & initial Kahn Ready Max-Heap */
        size_t *out_deg = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        size_t *rem_deps = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        size_t *dep_offsets = (size_t *)lci_arena_alloc(a, (n + 1u) * sizeof(size_t));
        size_t *seen_stamp = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        size_t *ready_heap = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        size_t *defer_scratch = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        size_t *bfs_q = (size_t *)lci_arena_alloc(a, n_alloc * sizeof(size_t));
        if (!out_deg || !rem_deps || !dep_offsets || !seen_stamp || !ready_heap || !defer_scratch || !bfs_q) {
            free(exe_cache.cached_root_wworkdir);
            return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
        }
        memset(out_deg, 0, n_alloc * sizeof(size_t));
        memset(rem_deps, 0, n_alloc * sizeof(size_t));
        memset(seen_stamp, 0, n_alloc * sizeof(size_t));

        size_t total_edges = 0;
        for (size_t v = 0; v < n; v++) {
            if (states[v] != LCI_RUN_PENDING) continue;
            const lci_task_def_t *def = &proj->tasks[v];
            size_t stamp = v + 1u;
            for (size_t d = 0; d < def->dep_count; d++) {
                int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                if (u >= 0 && (size_t)u < n && states[u] == LCI_RUN_PENDING && seen_stamp[u] != stamp) {
                    seen_stamp[u] = stamp;
                    out_deg[u]++;
                    rem_deps[v]++;
                    total_edges++;
                }
            }
        }

        dep_offsets[0] = 0;
        for (size_t i = 0; i < n; i++) {
            dep_offsets[i + 1u] = dep_offsets[i] + out_deg[i];
        }
        size_t edge_alloc = (total_edges > 0) ? total_edges : 1u;
        size_t *dep_targets = (size_t *)lci_arena_alloc(a, edge_alloc * sizeof(size_t));
        size_t *write_cur = out_deg; /* reuse out_deg as write cursor */
        if (!dep_targets) {
            free(exe_cache.cached_root_wworkdir);
            return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
        }
        memcpy(write_cur, dep_offsets, n * sizeof(size_t));
        memset(seen_stamp, 0, n_alloc * sizeof(size_t));

        for (size_t v = 0; v < n; v++) {
            if (states[v] != LCI_RUN_PENDING) continue;
            const lci_task_def_t *def = &proj->tasks[v];
            size_t stamp = v + 1u;
            for (size_t d = 0; d < def->dep_count; d++) {
                int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                if (u >= 0 && (size_t)u < n && states[u] == LCI_RUN_PENDING && seen_stamp[u] != stamp) {
                    seen_stamp[u] = stamp;
                    dep_targets[write_cur[u]++] = v;
                }
            }
        }

        lci_mt_sched_t sched;
        memset(&sched, 0, sizeof(sched));
        sched.arena = a;
        sched.proj = proj;
        sched.plan = plan;
        sched.sec_tbl = &sec_tbl;
        sched.seed_exe_cache = &exe_cache;
        sched.slots = slots;
        sched.max_slots = max_slots;
        sched.ram_cap_mb = ram_cap_mb;
        sched.io_poll_ms = io_poll_ms;
        sched.run_t0 = run_t0;
        const char *flake_env = getenv("LCI_ALLOW_FLAKE_RETRY");
        sched.allow_flake_retry = (flake_env != NULL && strcmp(flake_env, "1") == 0);
        sched.states = states;
        sched.rem_deps = rem_deps;
        sched.dep_offsets = dep_offsets;
        sched.dep_targets = dep_targets;
        sched.ready_heap = ready_heap;
        sched.ready_len = 0;
        sched.defer_scratch = defer_scratch;
        sched.bfs_q = bfs_q;
        sched.pending_count = pending_count;

        for (size_t i = 0; i < n; i++) {
            if (states[i] == LCI_RUN_PENDING && rem_deps[i] == 0) {
                lci_runner_heap_push(proj, plan, sched.ready_heap, &sched.ready_len, i);
            }
        }

        InitializeCriticalSectionAndSpinCount(&sched.cs, 2000u);
        InitializeConditionVariable(&sched.cv);
        sched.hAbortEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

        size_t num_workers = (pending_count < max_slots) ? pending_count : max_slots;
        if (num_workers < 1u) num_workers = 1u;
        if (num_workers > 128u) num_workers = 128u;

        lci_mt_worker_arg_t wargs[128];
        HANDLE hThreads[128];
        memset(hThreads, 0, sizeof(hThreads));

        for (size_t w = 0; w < num_workers; w++) {
            wargs[w].sched = &sched;
            wargs[w].slot_id = w;
        }
        for (size_t w = 1u; w < num_workers; w++) {
            hThreads[w] = CreateThread(NULL, 262144u, lci_mt_runner_worker, &wargs[w], 0, NULL);
        }

        /* Run slot 0 directly on the calling thread */
        (void)lci_mt_runner_worker(&wargs[0]);

        for (size_t w = 1u; w < num_workers; w++) {
            if (hThreads[w]) {
                WaitForSingleObject(hThreads[w], INFINITE);
                CloseHandle(hThreads[w]);
            }
        }

        if (sched.hAbortEvent) {
            CloseHandle(sched.hAbortEvent);
        }
        DeleteCriticalSection(&sched.cs);

        /* Finalize each upstream task before checking its dependents. Even a
           sibling cancelled before dispatch must block its entire subtree. */
        if (sched.pending_count > 0) {
            for (size_t ord = 0; ord < plan->selected_count; ord++) {
                size_t ti = plan->topo_order[ord];
                if (states[ti] != LCI_RUN_PENDING) continue;
                bool is_blocked = false;
                (void)lci_task_deps_satisfied(proj, plan, states, ti, &is_blocked);
                bool cancelled = sched.abort_requested && !is_blocked;
                plan->items[ti].status = cancelled ? LCI_STATUS_CANCELLED : LCI_STATUS_BLOCKED;
                plan->items[ti].failure_reason = is_blocked ? "upstream_dependency_failed" :
                    (cancelled ? "fail_fast_aborted" : "scheduler_deadlock_blocked");
                states[ti] = LCI_RUN_SKIP_OR_DONE;
                sched.pending_count--;
            }
        }
    }
#else
    for (size_t s = 0; s < max_slots; s++) {
        slots[s].read_fd = -1;
    }

    size_t running_count = 0;
    bool abort_requested = false;

    while (pending_count > 0 || running_count > 0) {
        /* 1. Propagate upstream dependency failures to pending tasks (blocked takes precedence over fail-fast cancelled) */
        bool blocked_any = true;
        while (blocked_any) {
            blocked_any = false;
            for (size_t ord = 0; ord < plan->selected_count; ord++) {
                size_t i = plan->topo_order[ord];
                if (states[i] != LCI_RUN_PENDING) continue;
                bool is_blocked = false;
                (void)lci_task_deps_satisfied(proj, plan, states, i, &is_blocked);
                if (is_blocked) {
                    plan->items[i].status = LCI_STATUS_BLOCKED;
                    plan->items[i].failure_reason = "upstream_dependency_failed";
                    states[i] = LCI_RUN_SKIP_OR_DONE;
                    pending_count--;
                    blocked_any = true;
                    continue;
                }
                if (abort_requested) {
                    plan->items[i].status = LCI_STATUS_CANCELLED;
                    plan->items[i].failure_reason = "fail_fast_aborted";
                    states[i] = LCI_RUN_SKIP_OR_DONE;
                    pending_count--;
                    blocked_any = true;
                }
            }
        }

        /* 2. Dispatch ready tasks up to max_slots & RAM/mutex constraints */
        if (!abort_requested && running_count < max_slots && pending_count > 0) {
            uint64_t active_ram_mb = 0;
            for (size_t s = 0; s < max_slots; s++) {
                if (slots[s].active) {
                    active_ram_mb += proj->tasks[slots[s].task_idx].est_ram_mb;
                }
            }

            for (size_t ord = 0; ord < plan->selected_count && running_count < max_slots; ord++) {
                size_t i = plan->topo_order[ord];
                if (states[i] != LCI_RUN_PENDING) continue;

                bool is_blocked = false;
                if (!lci_task_deps_satisfied(proj, plan, states, i, &is_blocked)) {
                    continue;
                }
                if (lci_mutex_conflict(proj, slots, max_slots, i)) {
                    continue;
                }
                if (running_count > 0 &&
                    ram_cap_mb > 0 &&
                    active_ram_mb + proj->tasks[i].est_ram_mb > ram_cap_mb) {
                    continue;
                }

                size_t free_slot = max_slots;
                for (size_t s = 0; s < max_slots; s++) {
                    if (!slots[s].active) {
                        free_slot = s;
                        break;
                    }
                }
                if (free_slot == max_slots) break;

                if (lci_spawn_task(proj, plan, &exe_cache, i, &slots[free_slot])) {
                    states[i] = LCI_RUN_RUNNING;
                    pending_count--;
                    running_count++;
                    active_ram_mb += proj->tasks[i].est_ram_mb;
                } else {
                    plan->items[i].status = LCI_STATUS_FAILED;
                    plan->items[i].exit_code = 127;
                    plan->items[i].failure_reason = "process_spawn_failed";
                    states[i] = LCI_RUN_SKIP_OR_DONE;
                    pending_count--;
                    if (!plan->has_first_failure) {
                        plan->has_first_failure = true;
                        plan->first_failure_ms = lci_now_ms() - run_t0;
                    }
                    if (plan->fail_fast) {
                        abort_requested = true;
                        break;
                    }
                }
            }
        }

        if (running_count == 0) {
            if (pending_count == 0) break;
            for (size_t i = 0; i < n; i++) {
                if (states[i] == LCI_RUN_PENDING) {
                    plan->items[i].status = LCI_STATUS_BLOCKED;
                    plan->items[i].failure_reason = "scheduler_deadlock_blocked";
                    states[i] = LCI_RUN_SKIP_OR_DONE;
                    pending_count--;
                }
            }
            break;
        }

        /* 3. Poll active child processes, drain pipes, enforce timeouts & fail_fast */
        bool any_finished = false;
        bool any_pipe_io = false;
        double now_ms = lci_now_ms();
        for (size_t s = 0; s < max_slots; s++) {
            if (!slots[s].active) continue;
            size_t tidx = slots[s].task_idx;
            lci_plan_item_t *item = &plan->items[tidx];

            if (lci_posix_drain_fd(&slots[s])) any_pipe_io = true;
            int wstatus = 0;
            pid_t wr = waitpid(slots[s].pid, &wstatus, WNOHANG);
            if (wr == slots[s].pid) {
                int ec = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : (128 + WTERMSIG(wstatus));
                item->exit_code = ec;
                item->wall_ms = lci_now_ms() - slots[s].start_ms;
                lci_close_posix_slot(a, &sec_tbl, &slots[s], item);
                running_count--;
                any_finished = true;
                lci_handle_child_exit(plan, states, tidx, ec, run_t0, &pending_count, &abort_requested);
            } else if (!abort_requested && slots[s].timeout_ms > 0 &&
                       (now_ms - slots[s].start_ms) >= (double)slots[s].timeout_ms) {
                kill(-slots[s].pid, SIGKILL);
                waitpid(slots[s].pid, &wstatus, 0);
                item->exit_code = 124;
                item->wall_ms = lci_now_ms() - slots[s].start_ms;
                item->status = LCI_STATUS_TIMED_OUT;
                item->failure_reason = "task_timeout_exceeded";
                lci_close_posix_slot(a, &sec_tbl, &slots[s], item);
                states[tidx] = LCI_RUN_SKIP_OR_DONE;
                running_count--;
                any_finished = true;
                lci_record_failure_event(plan, run_t0, &abort_requested);
            }
        }

        if (abort_requested && running_count > 0) {
            for (size_t s = 0; s < max_slots; s++) {
                if (!slots[s].active) continue;
                kill(-slots[s].pid, SIGKILL);
            }
            for (size_t s = 0; s < max_slots; s++) {
                if (!slots[s].active) continue;
                int wstatus = 0;
                size_t tidx = slots[s].task_idx;
                lci_plan_item_t *item = &plan->items[tidx];
                waitpid(slots[s].pid, &wstatus, 0);
                item->exit_code = 130;
                item->wall_ms = lci_now_ms() - slots[s].start_ms;
                item->status = LCI_STATUS_CANCELLED;
                item->failure_reason = "fail_fast_aborted";
                lci_close_posix_slot(a, &sec_tbl, &slots[s], item);
                states[tidx] = LCI_RUN_SKIP_OR_DONE;
                running_count--;
                any_finished = true;
            }
        }

        if (!any_finished && running_count > 0) {
            int wait_ms = any_pipe_io ? 1 : (int)io_poll_ms;
            double t_now = lci_now_ms();
            for (size_t s = 0; s < max_slots; s++) {
                if (!slots[s].active || slots[s].timeout_ms == 0) continue;
                double rem = (double)slots[s].timeout_ms - (t_now - slots[s].start_ms);
                if (rem <= 0.0) { wait_ms = 0; break; }
                if ((int)rem < wait_ms) wait_ms = (int)rem;
            }
            if (wait_ms > 0) {
                struct pollfd pfds[128];
                nfds_t nf = 0;
                for (size_t s = 0; s < max_slots && nf < 128; s++) {
                    if (slots[s].active && slots[s].read_fd >= 0) {
                        pfds[nf].fd = slots[s].read_fd;
                        pfds[nf].events = POLLIN | POLLHUP;
                        pfds[nf].revents = 0;
                        nf++;
                    }
                }
                if (nf > 0) {
                    (void)poll(pfds, nf, wait_ms);
                } else {
                    struct timespec ts = { 0, (long)wait_ms * 1000000L };
                    nanosleep(&ts, NULL);
                }
            }
        }
    }
#endif

    plan->execution_wall_ms = lci_now_ms() - run_t0;
#ifdef _WIN32
    free(exe_cache.cached_root_wworkdir);
    exe_cache.cached_root_wworkdir = NULL;
#endif

    /* Post-Run TOCTOU Source Mutation Check (parallel full-byte disk rehash whenever child tasks ran) */
    if (had_pending_work) {
        char post_sha[65];
        memset(post_sha, 0, sizeof(post_sha));
        lci_compute_active_input_snapshot_ex(a, host, proj, delta, plan->active_modules, true, post_sha);

        if (strcmp(pre_sha, post_sha) != 0) {
            plan->toctou_drift_detected = true;
            for (size_t i = 0; i < n; i++) {
                if (plan->items[i].selected && plan->items[i].status == LCI_STATUS_PASSED) {
                    plan->items[i].status = LCI_STATUS_UNKNOWN;
                    plan->items[i].failure_reason = "source_modified_during_execution";
                }
            }
            double jt0 = lci_now_ms();
            lci_listener_commit_run(a, proj, delta, plan);
            plan->journal_commit_ms = lci_now_ms() - jt0;
            plan->total_wall_ms = plan->change_detect_ms + plan->impact_and_select_ms +
                                  plan->dag_plan_ms + plan->execution_wall_ms + plan->journal_commit_ms;
            return LCI_EXIT_STALE_OR_TOCTOU_DRIFT;
        }
    }

    /* Ingest opt-in dynamic file-access traces (.lci/index/observed_deps.tsv) before committing */
    if (had_pending_work && plan->trace_deps) {
        lci_trace_ingest_all(a, proj, plan);
    }

    /* Persist VRC cache entries in parallel across worker threads & enforce budget once */
    lci_cache_store_batch_parallel(host, proj, plan);

    double jt0 = lci_now_ms();
    lci_listener_commit_run(a, proj, delta, plan);
    plan->journal_commit_ms = lci_now_ms() - jt0;
    plan->total_wall_ms = plan->change_detect_ms + plan->impact_and_select_ms +
                          plan->dag_plan_ms + plan->execution_wall_ms + plan->journal_commit_ms;

    bool any_blocked = false;
    for (size_t i = 0; i < n; i++) {
        if (!plan->items[i].selected) continue;
        lci_status_t st = plan->items[i].status;
        if (st == LCI_STATUS_FAILED || st == LCI_STATUS_TIMED_OUT ||
            st == LCI_STATUS_CANCELLED || st == LCI_STATUS_UNKNOWN) {
            return LCI_EXIT_VERIFICATION_FAILED;
        }
        if (st == LCI_STATUS_BLOCKED) {
            any_blocked = true;
        }
    }
    if (any_blocked) {
        return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
    }

    return LCI_EXIT_OK;
}
