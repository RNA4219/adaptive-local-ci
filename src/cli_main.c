#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#ifdef __APPLE__
#include <mach-o/dyld.h>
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
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* =========================================================================
 * Safe Helpers (Zero raw unsafe C string functions, zero external deps)
 * ========================================================================= */

static void safe_copy_str(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) {
        n = dst_cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void get_self_exe_path(const char *argv0, char *out, size_t cap) {
    if (!out || cap == 0) {
        return;
    }
    out[0] = '\0';
#ifdef _WIN32
    wchar_t wbuf[1024];
    DWORD len = GetModuleFileNameW(NULL, wbuf, 1024);
    if (len > 0 && len < 1024) {
        wbuf[len] = L'\0';
        if (WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, out, (int)cap, NULL, NULL) > 0) {
            return;
        }
    }
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)cap;
    if (_NSGetExecutablePath(out, &sz) == 0) {
        return;
    }
#else
    ssize_t len = readlink("/proc/self/exe", out, cap - 1);
    if (len > 0) {
        out[(size_t)len] = '\0';
        return;
    }
#endif
    safe_copy_str(out, cap, argv0 ? argv0 : "lci");
}

static uint64_t get_file_bytes(const char *path) {
    if (!path || !path[0]) {
        return 0;
    }
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) {
        return 0;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return 0;
    }
    long sz = ftell(fp);
    fclose(fp);
    return (sz > 0) ? (uint64_t)sz : 0;
}

static void rm_tree_recursive(const char *path) {
    if (!path || !path[0]) {
        return;
    }
#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    wchar_t wpat[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, pattern, -1, wpat, 1024) > 0) {
        WIN32_FIND_DATAW ffd;
        HANDLE h = FindFirstFileW(wpat, &ffd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) {
                    continue;
                }
                char cname[512];
                if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, cname, (int)sizeof(cname), NULL, NULL) <= 0) {
                    continue;
                }
                char child[1024];
                snprintf(child, sizeof(child), "%s\\%s", path, cname);
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    rm_tree_recursive(child);
                } else {
                    wchar_t wchild[1024];
                    if (MultiByteToWideChar(CP_UTF8, 0, child, -1, wchild, 1024) > 0) {
                        SetFileAttributesW(wchild, FILE_ATTRIBUTE_NORMAL);
                        DeleteFileW(wchild);
                    }
                }
            } while (FindNextFileW(h, &ffd));
            FindClose(h);
        }
    }
    wchar_t wdir[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wdir, 1024) > 0) {
        RemoveDirectoryW(wdir);
    }
#else
    DIR *d = opendir(path);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            char child[1024];
            snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
            struct stat st;
            if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
                rm_tree_recursive(child);
            } else {
                unlink(child);
            }
        }
        closedir(d);
    }
    rmdir(path);
#endif
}

static bool parse_u64_arg(const char *s, uint64_t *out) {
    if (!s || !s[0]) {
        return false;
    }
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (!isdigit((unsigned char)s[i])) {
            return false;
        }
    }
    char *endp = NULL;
    unsigned long long val = strtoull(s, &endp, 10);
    if (!endp || *endp != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_int_arg(const char *s, int *out, int min_val, int max_val) {
    uint64_t v = 0;
    if (!parse_u64_arg(s, &v)) {
        return false;
    }
    if (v < (uint64_t)min_val || v > (uint64_t)max_val) {
        return false;
    }
    *out = (int)v;
    return true;
}

/* =========================================================================
 * CLI Options & Usage
 * ========================================================================= */

typedef struct {
    const char *repo_dir;
    const char *config_path;
    const char *shared_state_dir;
    bool json;
    bool quiet;
    bool help;
    bool version;
    const char *subcmd;
    /* Subcommand flags */
    bool trust;
    bool force;
    bool fast_flag;
    bool strict;
    bool no_cache;
    bool allow_unsound_pts;
    bool sub_package_tests;
    bool trace_deps;
    bool fail_fast;
    bool keep_going;
    bool require_integration_ready;
    bool require_fresh_base;
    bool require_all_platforms;
    bool flaky_only;
    bool repair;
    bool aggressive;
    bool has_jobs;
    int jobs;
    bool has_timeout;
    uint32_t timeout_ms;
    bool has_ram_budget;
    uint64_t ram_budget_mb;
    bool has_disk_min;
    uint64_t disk_min_mb;
    bool has_max_cache;
    uint64_t max_cache_mb;
    bool has_max_journal;
    uint64_t max_journal_mb;
    int limit;
    int iterations;
    int lifecycle_runs;
    lci_mode_t mode;
    bool mode_explicit;
    lci_strategy_t strategy;
    bool strategy_explicit;
    const char *base_ref;
    const char *range_ref;
    const char *format;
    const char *explain_task_id;
    const char *cache_subcmd;
} lci_cli_opts_t;

static void print_usage(FILE *fp) {
    fprintf(fp,
        "adaptive-local-ci (lci) %s [%s]\n"
        "Usage:\n"
        "  lci [--repo <dir>] [--config <path>] [--shared-state <dir>] [--json] [--quiet] <subcommand> [flags]\n\n"
        "Subcommands:\n"
        "  init        [--trust] [--force] [--json]\n"
        "  inspect     [--base <rev>] [--range <a..b>] [--json]\n"
        "  doctor      [--fast] [--strict] [--json]\n"
        "  plan        [--fast|--adaptive|--full|--audit] [--strategy <name>] [--no-cache] [--sub-package] [--base <rev>] [--range <a..b>] [--allow-unsound-pts] [--json]\n"
        "  run         [--fast|--adaptive|--full|--audit] [--strategy <name>] [--no-cache] [--sub-package] [--trace-deps] [--trust] [--jobs <N>] [--timeout-ms <T>]\n"
        "              [--ram-budget-mb <M>] [--disk-min-mb <D>] [--fail-fast] [--keep-going] [--base <rev>] [--range <a..b>]\n"
        "              [--allow-unsound-pts] [--require-integration-ready] [--require-fresh-base] [--require-all-platforms] [--json]\n"
        "  explain     [<task_id>] [--base <rev>] [--range <a..b>] [--json]\n"
        "  graph       [--format json|dot] [--json]\n"
        "  history     [--flaky-only] [--limit <K>] [--json]\n"
        "  cache stats [--json]\n"
        "  cache verify [--repair] [--json]\n"
        "  cache gc    [--max-cache-mb <M>] [--max-journal-mb <J>] [--aggressive] [--json]\n"
        "  benchmark   [--iterations <N>] [--lifecycle-runs <R>] [--json]\n\n"
        "Global flags:\n"
        "  --version, -V    Print engine and policy version\n"
        "  --help, -h       Show this help\n",
        LCI_VERSION, LCI_POLICY_VERSION);
}

static bool try_parse_global_flag(int argc, char **argv, int *idx, lci_cli_opts_t *opts, char *err, size_t err_cap) {
    const char *arg = argv[*idx];
    if (strcmp(arg, "--json") == 0) {
        opts->json = true;
        return true;
    }
    if (strcmp(arg, "--quiet") == 0 || strcmp(arg, "-q") == 0) {
        opts->quiet = true;
        return true;
    }
    if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
        opts->version = true;
        return true;
    }
    if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
        opts->help = true;
        return true;
    }
    if (strcmp(arg, "--repo") == 0) {
        if (*idx + 1 >= argc) {
            snprintf(err, err_cap, "Missing argument for --repo");
            return false;
        }
        opts->repo_dir = argv[++(*idx)];
        return true;
    }
    if (strcmp(arg, "--config") == 0) {
        if (*idx + 1 >= argc) {
            snprintf(err, err_cap, "Missing argument for --config");
            return false;
        }
        opts->config_path = argv[++(*idx)];
        return true;
    }
    if (strcmp(arg, "--shared-state") == 0) {
        if (*idx + 1 >= argc) {
            snprintf(err, err_cap, "Missing argument for --shared-state");
            return false;
        }
        opts->shared_state_dir = argv[++(*idx)];
        return true;
    }
    return false;
}

static bool is_global_flag_name(const char *arg) {
    return strcmp(arg, "--json") == 0 ||
           strcmp(arg, "--quiet") == 0 || strcmp(arg, "-q") == 0 ||
           strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0 ||
           strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0 ||
           strcmp(arg, "--repo") == 0 ||
           strcmp(arg, "--config") == 0 ||
           strcmp(arg, "--shared-state") == 0;
}

/* =========================================================================
 * Standardized JSON Envelope Emitter (lci.report.v1)
 * ========================================================================= */

static void emit_non_guarantees_json(lci_buf_t *b) {
    lci_buf_append_str(b,
        "\"non_guarantees\":["
        "\"Local CI pass does not guarantee remote multi-OS matrix CI, post-merge semantic compatibility with concurrent branches, or production deployment safety.\","
        "\"Pre-integration branch pass does not guarantee post-merge mainline pass under concurrent branch integration (Non-Compositionality Law).\","
        "\"Local workstation execution does not establish production release safety or SLSA L3 isolated-builder provenance.\","
        "\"Finite zero-miss benchmark results do not prove universal absence of escapes under dynamic reflection or undeclared side effects.\""
        "]");
}

static void emit_error_json(const char *cmd, const char *mode_label, lci_exit_code_t code, const char *gate_status, const char *message) {
    lci_buf_t b;
    lci_buf_init(&b, 1024);
    lci_buf_append_str(&b, "{");
    lci_buf_append_str(&b, "\"schema\":\"lci.report.v1\",");
    lci_buf_append_str(&b, "\"version\":");
    lci_buf_append_json_str(&b, LCI_VERSION);
    lci_buf_append_str(&b, ",\"policy_version\":");
    lci_buf_append_json_str(&b, LCI_POLICY_VERSION);
    lci_buf_append_str(&b, ",\"command\":");
    lci_buf_append_json_str(&b, cmd ? cmd : "cli");
    lci_buf_append_str(&b, ",\"mode\":");
    lci_buf_append_json_str(&b, mode_label ? mode_label : "plan_only");
    lci_buf_append_fmt(&b, ",\"exit_code\":%d", (int)code);
    lci_buf_append_str(&b, ",\"gate_status\":");
    lci_buf_append_json_str(&b, gate_status ? gate_status : "error");
    lci_buf_append_str(&b, ",\"error\":");
    lci_buf_append_json_str(&b, message ? message : "unknown error");
    lci_buf_append_str(&b, ",\"optimality_class\":\"none\",\"selection_strategy\":\"none\",");
    lci_buf_append_str(&b, "\"timings_ms\":{\"change_detect_ms\":0.0,\"impact_and_select_ms\":0.0,\"dag_plan_ms\":0.0,\"execution_wall_ms\":0.0,\"journal_commit_ms\":0.0,\"total_wall_ms\":0.0,\"first_failure_ms\":null},");
    lci_buf_append_str(&b, "\"change_summary\":{\"base_ref\":\"HEAD\",\"merge_base_drift\":false,\"staged_count\":0,\"unstaged_count\":0,\"untracked_count\":0,\"global_invalidation\":false,\"changed_files\":[],\"impact_scope\":{\"known_modules\":[],\"estimated_modules\":[],\"unknown_escalation\":false}},");
    lci_buf_append_str(&b, "\"history_freshness\":{\"state\":\"cold_empty\",\"compacted_runs\":0,\"unfolded_segments_merged\":0},");
    lci_buf_append_str(&b, "\"plan_and_results\":{\"selected_tasks\":[],\"omitted_tasks\":[],\"unverified_surfaces\":[\"remote_ci_matrix\",\"post_merge_concurrent_branches\"],\"rerun_targets\":[]},");
    emit_non_guarantees_json(&b);
    lci_buf_append_str(&b, "}\n");
    fwrite(b.data, 1, b.len, stdout);
    lci_buf_free(&b);
}

static const char *task_policy_str(lci_cache_policy_t p) {
    switch (p) {
        case LCI_CACHE_HERMETIC: return "hermetic_deterministic";
        case LCI_CACHE_CONDITIONAL_TTL: return "conditional_ttl";
        case LCI_CACHE_NEVER: return "non_deterministic_or_external";
        default: return "hermetic_deterministic";
    }
}

static bool has_cross_platform_unsupported(const lci_project_t *proj, const lci_host_info_t *host, const lci_plan_t *plan) {
    if (plan) {
        for (size_t i = 0; i < plan->item_count; i++) {
            if (plan->items[i].status == LCI_STATUS_UNSUPPORTED) {
                return true;
            }
        }
    }
    if (proj && host) {
        for (size_t i = 0; i < proj->task_count; i++) {
            const lci_task_def_t *td = &proj->tasks[i];
            if (td->supported_os_count > 0 && td->supported_os_count < 3) {
                return true;
            }
        }
    }
    return false;
}

static void emit_report_envelope_begin(
    lci_buf_t *b,
    const char *cmd,
    const char *mode_label,
    lci_exit_code_t exit_code,
    const char *gate_status,
    const lci_project_t *proj,
    const lci_host_info_t *host,
    const lci_delta_t *delta,
    const lci_journal_t *journal,
    const lci_plan_t *plan,
    bool fast_partial_deferral
) {
    lci_buf_append_str(b, "{");
    lci_buf_append_str(b, "\"schema\":\"lci.report.v1\",");
    lci_buf_append_str(b, "\"version\":");
    lci_buf_append_json_str(b, LCI_VERSION);
    lci_buf_append_str(b, ",\"policy_version\":");
    lci_buf_append_json_str(b, LCI_POLICY_VERSION);
    lci_buf_append_str(b, ",\"command\":");
    lci_buf_append_json_str(b, cmd);
    lci_buf_append_str(b, ",\"mode\":");
    lci_buf_append_json_str(b, mode_label);
    lci_buf_append_fmt(b, ",\"exit_code\":%d", (int)exit_code);
    lci_buf_append_str(b, ",\"gate_status\":");
    lci_buf_append_json_str(b, gate_status);

    const char *opt_cls = (plan && plan->optimality_class) ? plan->optimality_class : "feasible_priority_approximation";
    const char *strat_lbl = (plan && plan->strategy_used_label) ? plan->strategy_used_label : "hybrid_adaptive";
    lci_buf_append_str(b, ",\"optimality_class\":");
    lci_buf_append_json_str(b, opt_cls);
    lci_buf_append_str(b, ",\"selection_strategy\":");
    lci_buf_append_json_str(b, strat_lbl);

    /* Timings */
    double cd_ms = plan ? plan->change_detect_ms : 0.0;
    double is_ms = plan ? plan->impact_and_select_ms : 0.0;
    double dp_ms = plan ? plan->dag_plan_ms : 0.0;
    double ex_ms = plan ? plan->execution_wall_ms : 0.0;
    double jc_ms = plan ? plan->journal_commit_ms : 0.0;
    double tot_ms = plan ? plan->total_wall_ms : 0.0;
    lci_buf_append_fmt(b,
        ",\"timings_ms\":{\"change_detect_ms\":%.3f,\"impact_and_select_ms\":%.3f,\"dag_plan_ms\":%.3f,"
        "\"execution_wall_ms\":%.3f,\"journal_commit_ms\":%.3f,\"total_wall_ms\":%.3f,\"first_failure_ms\":",
        cd_ms, is_ms, dp_ms, ex_ms, jc_ms, tot_ms);
    if (plan && plan->has_first_failure) {
        lci_buf_append_fmt(b, "%.3f", plan->first_failure_ms);
    } else {
        lci_buf_append_str(b, "null");
    }
    lci_buf_append_str(b, "}");

    /* Change summary */
    lci_buf_append_str(b, ",\"change_summary\":{");
    lci_buf_append_str(b, "\"base_ref\":");
    lci_buf_append_json_str(b, (delta && delta->base_ref[0]) ? delta->base_ref : "HEAD");
    lci_buf_append_str(b, ",\"head_sha\":");
    lci_buf_append_json_str(b, delta ? delta->head_sha : "");
    lci_buf_append_fmt(b,
        ",\"merge_base_drift\":%s,\"staged_count\":%zu,\"unstaged_count\":%zu,\"untracked_count\":%zu,\"range_count\":%zu,"
        "\"global_invalidation\":%s",
        (delta && delta->merge_base_drift) ? "true" : "false",
        delta ? delta->staged_count : 0,
        delta ? delta->unstaged_count : 0,
        delta ? delta->untracked_count : 0,
        delta ? delta->range_count : 0,
        (delta && delta->global_invalidation) ? "true" : "false");
    lci_buf_append_str(b, ",\"global_reason\":");
    if (delta && delta->global_reason && delta->global_reason[0]) {
        lci_buf_append_json_str(b, delta->global_reason);
    } else {
        lci_buf_append_str(b, "null");
    }

    lci_buf_append_str(b, ",\"changed_files\":[");
    if (delta && delta->changes) {
        for (size_t i = 0; i < delta->change_count; i++) {
            if (i > 0) {
                lci_buf_append_char(b, ',');
            }
            const lci_file_change_t *fc = &delta->changes[i];
            lci_buf_append_str(b, "{\"path\":");
            lci_buf_append_json_str(b, fc->path ? fc->path : "");
            lci_buf_append_str(b, ",\"kind\":");
            lci_buf_append_json_str(b, fc->op_kind ? fc->op_kind : "modified");
            lci_buf_append_str(b, ",\"category\":");
            lci_buf_append_json_str(b, fc->change_class ? fc->change_class : "source");
            lci_buf_append_str(b, ",\"source_state\":");
            lci_buf_append_json_str(b, fc->source_state ? fc->source_state : "unstaged");
            lci_buf_append_char(b, '}');
        }
    }
    lci_buf_append_str(b, "],\"impact_scope\":{\"known_modules\":[");
    if (proj && plan && plan->affected_modules_known) {
        bool first = true;
        for (size_t i = 0; i < proj->module_count; i++) {
            if (plan->affected_modules_known[i]) {
                if (!first) {
                    lci_buf_append_char(b, ',');
                }
                first = false;
                lci_buf_append_json_str(b, proj->modules[i].id ? proj->modules[i].id : "");
            }
        }
    }
    lci_buf_append_str(b, "],\"estimated_modules\":[");
    if (proj && plan && plan->affected_modules_estimated) {
        bool first = true;
        for (size_t i = 0; i < proj->module_count; i++) {
            if (plan->affected_modules_estimated[i]) {
                if (!first) {
                    lci_buf_append_char(b, ',');
                }
                first = false;
                lci_buf_append_json_str(b, proj->modules[i].id ? proj->modules[i].id : "");
            }
        }
    }
    lci_buf_append_fmt(b, "],\"unknown_escalation\":%s}}",
        (plan && plan->unknown_escalation) ? "true" : "false");

    /* History freshness */
    const char *hf_state = (journal && journal->freshness_state) ? journal->freshness_state : "cold_empty";
    lci_buf_append_str(b, ",\"history_freshness\":{\"state\":");
    lci_buf_append_json_str(b, hf_state);
    lci_buf_append_fmt(b, ",\"compacted_runs\":%u,\"unfolded_segments_merged\":%u}",
        journal ? journal->compacted_runs : 0u,
        journal ? journal->segments_folded_now : 0u);

    /* Plan and results */
    lci_buf_append_fmt(b, ",\"plan_and_results\":{\"critical_path_ms\":%llu,\"selected_tasks\":[",
        (unsigned long long)(plan ? plan->critical_path_ms : 0ULL));

    if (plan && plan->items) {
        bool first_sel = true;
        for (size_t i = 0; i < plan->item_count; i++) {
            const lci_plan_item_t *it = &plan->items[i];
            if (!it->selected) {
                continue;
            }
            if (!first_sel) {
                lci_buf_append_char(b, ',');
            }
            first_sel = false;
            const char *tid = (it->def && it->def->id) ? it->def->id : "";
            const char *tmod = (it->def && it->def->module_id) ? it->def->module_id : "";
            const char *tcat = (it->def && it->def->category) ? it->def->category : "custom";
            int ttier = it->def ? it->def->tier : 1;
            lci_buf_append_str(b, "{\"id\":");
            lci_buf_append_json_str(b, tid);
            lci_buf_append_str(b, ",\"module\":");
            lci_buf_append_json_str(b, tmod);
            lci_buf_append_str(b, ",\"category\":");
            lci_buf_append_json_str(b, tcat);
            lci_buf_append_fmt(b, ",\"tier\":%d,\"status\":", ttier);
            lci_buf_append_json_str(b, lci_status_str(it->status));
            lci_buf_append_fmt(b, ",\"priority_score\":%lld,\"bottom_level_ms\":%llu,\"impact_confidence\":",
                (long long)it->priority_score, (unsigned long long)it->bottom_level_ms);
            lci_buf_append_json_str(b, lci_confidence_str(it->impact_confidence));
            lci_buf_append_str(b, ",\"selection_reason\":");
            lci_buf_append_json_str(b, it->selection_reason ? it->selection_reason : "selected");
            if (it->cache_key[0]) {
                lci_buf_append_str(b, ",\"cache_key\":");
                lci_buf_append_json_str(b, it->cache_key);
            }
            if (it->status == LCI_STATUS_CACHED) {
                lci_buf_append_str(b, ",\"omission_reason\":\"verifying_trace_cache_hit\"");
            }
            if (it->sub_package_filter && it->sub_package_filter[0]) {
                lci_buf_append_str(b, ",\"sub_package_filter\":");
                lci_buf_append_json_str(b, it->sub_package_filter);
                if (it->effective_command && it->effective_command[0]) {
                    lci_buf_append_str(b, ",\"effective_command\":");
                    lci_buf_append_json_str(b, it->effective_command);
                }
            }
            if (it->observed_file_count > 0) {
                lci_buf_append_fmt(b, ",\"observed_file_count\":%zu", it->observed_file_count);
            }
            lci_buf_append_fmt(b, ",\"wall_ms\":%.3f,\"cpu_ms\":%.3f,\"peak_ram_mb\":%.3f,\"exit_code\":%d,\"failure_reason\":",
                it->wall_ms, it->cpu_ms, it->peak_ram_mb, it->exit_code);
            if (it->failure_reason && it->failure_reason[0]) {
                lci_buf_append_json_str(b, it->failure_reason);
            } else {
                lci_buf_append_str(b, "null");
            }
            lci_buf_append_fmt(b, ",\"flaky_candidate\":%s,\"flaky_retried\":%s",
                it->flaky_candidate ? "true" : "false",
                it->flaky_retried ? "true" : "false");
            if (it->output_tail && it->output_tail[0]) {
                lci_buf_append_str(b, ",\"output_tail\":");
                lci_buf_append_json_str(b, it->output_tail);
            }
            lci_buf_append_char(b, '}');
        }
    }

    /* Omitted tasks with all 8 mandatory audit fields */
    lci_buf_append_str(b, "],\"omitted_tasks\":[");
    if (plan && plan->items) {
        bool first_om = true;
        char policy_buf[128];
        snprintf(policy_buf, sizeof(policy_buf), "%s_%s", mode_label, LCI_POLICY_VERSION);

        /* Pre-serialize related_changes once instead of re-escaping up to 16 paths for every omitted task */
        lci_buf_t rel_changes_json;
        lci_buf_init(&rel_changes_json, 256);
        if (delta && delta->changes) {
            size_t cap_c = delta->change_count > 16 ? 16 : delta->change_count;
            for (size_t c = 0; c < cap_c; c++) {
                if (c > 0) {
                    lci_buf_append_char(&rel_changes_json, ',');
                }
                lci_buf_append_json_str(&rel_changes_json, delta->changes[c].path ? delta->changes[c].path : "");
            }
        }

        for (size_t i = 0; i < plan->item_count; i++) {
            const lci_plan_item_t *it = &plan->items[i];
            if (it->selected) {
                continue;
            }
            if (!first_om) {
                lci_buf_append_char(b, ',');
            }
            first_om = false;
            const char *tid = (it->def && it->def->id) ? it->def->id : "";
            const char *tcat = (it->def && it->def->category) ? it->def->category : "custom";
            const char *om_reason = (it->omission_reason && it->omission_reason[0])
                ? it->omission_reason
                : (it->status == LCI_STATUS_UNSUPPORTED ? "host_os_unsupported" : "unaffected_by_delta");

            lci_buf_append_str(b, "{\"task_id\":");
            lci_buf_append_json_str(b, tid);
            lci_buf_append_str(b, ",\"category\":");
            lci_buf_append_json_str(b, tcat);
            lci_buf_append_str(b, ",\"status\":");
            lci_buf_append_json_str(b, lci_status_str(it->status));
            lci_buf_append_str(b, ",\"omission_reason\":");
            lci_buf_append_json_str(b, om_reason);

            /* 3. related_changes (pre-serialized) */
            lci_buf_append_str(b, ",\"related_changes\":[");
            if (rel_changes_json.len > 0 && rel_changes_json.data) {
                lci_buf_append_bytes(b, rel_changes_json.data, rel_changes_json.len);
            }

            /* 4. dependencies_evaluated */
            lci_buf_append_str(b, "],\"dependencies_evaluated\":[");
            if (it->dep_chain_desc && it->dep_chain_desc[0]) {
                lci_buf_append_json_str(b, it->dep_chain_desc);
            } else {
                char dep_buf[256];
                const char *tmod = (it->def && it->def->module_id) ? it->def->module_id : "unknown";
                snprintf(dep_buf, sizeof(dep_buf), "%s (confidence=%s)", tmod, lci_confidence_str(it->impact_confidence));
                lci_buf_append_json_str(b, dep_buf);
            }

            /* 5. history_referenced */
            const lci_task_hist_t *hist = (journal && tid[0]) ? lci_journal_find(journal, tid) : NULL;
            double fail_rate = (hist && hist->runs > 0) ? ((double)hist->failures / (double)hist->runs) : 0.0;
            lci_buf_append_str(b, "],\"history_referenced\":{\"freshness\":");
            lci_buf_append_json_str(b, hf_state);
            lci_buf_append_fmt(b, ",\"compacted_runs\":%u,\"runs\":%u,\"failure_rate\":%.4f,\"last_epoch_s\":%lld,\"flaky\":%s}",
                journal ? journal->compacted_runs : 0u,
                hist ? hist->runs : 0u,
                fail_rate,
                hist ? (long long)hist->last_epoch_s : 0LL,
                (hist && hist->flaky_candidate) ? "true" : (it->flaky_candidate ? "true" : "false"));

            /* 6. policy_applied */
            lci_buf_append_str(b, ",\"policy_applied\":");
            lci_buf_append_json_str(b, policy_buf);

            /* 7. decision_assumptions */
            lci_buf_append_str(b, ",\"decision_assumptions\":[");
            if (strcmp(om_reason, "fast_mode_tier_deferral") == 0) {
                lci_buf_append_str(b, "\"Fast mode defers Tier >= 2 tasks; full or adaptive run required before integration\"");
            } else if (strcmp(om_reason, "host_os_unsupported") == 0) {
                lci_buf_append_str(b, "\"Task requires non-host OS or architecture; deferred to remote matrix CI\"");
            } else {
                lci_buf_append_str(b, "\"No undeclared cross-workspace filesystem reads outside declared module dependencies\"");
            }

            /* 8. non_guaranteed_scope */
            lci_buf_append_str(b, "],\"non_guaranteed_scope\":[");
            if (it->non_guaranteed_scope && it->non_guaranteed_scope[0]) {
                lci_buf_append_json_str(b, it->non_guaranteed_scope);
            } else {
                lci_buf_append_str(b, "\"Remote multi-OS matrix and undeclared runtime/dynamic side effects\"");
            }
            lci_buf_append_str(b, "]}");
        }
        lci_buf_free(&rel_changes_json);
    }

    /* unverified_surfaces */
    lci_buf_append_str(b, "],\"unverified_surfaces\":[\"remote_ci_matrix\",\"post_merge_concurrent_branches\"");
    if (has_cross_platform_unsupported(proj, host, plan)) {
        lci_buf_append_str(b, ",\"cross_platform_host_tasks\"");
    }
    if (fast_partial_deferral) {
        lci_buf_append_str(b, ",\"deferred_higher_tier_gates\"");
    }
    if (delta && delta->merge_base_drift) {
        lci_buf_append_str(b, ",\"reverify_against_updated_main\"");
    }
    if (plan && plan->toctou_drift_detected) {
        lci_buf_append_str(b, ",\"source_modified_during_execution\"");
    }
    lci_buf_append_str(b, "],\"rerun_targets\":[");
    if (plan && plan->items) {
        bool first_rr = true;
        for (size_t i = 0; i < plan->item_count; i++) {
            const lci_plan_item_t *it = &plan->items[i];
            if (it->status == LCI_STATUS_FAILED ||
                it->status == LCI_STATUS_TIMED_OUT ||
                it->status == LCI_STATUS_CANCELLED ||
                it->status == LCI_STATUS_BLOCKED ||
                it->status == LCI_STATUS_UNKNOWN) {
                if (!first_rr) {
                    lci_buf_append_char(b, ',');
                }
                first_rr = false;
                lci_buf_append_json_str(b, (it->def && it->def->id) ? it->def->id : "");
            }
        }
    }
    lci_buf_append_str(b, "]},");
    emit_non_guarantees_json(b);
}

static void emit_report_envelope_end(lci_buf_t *b) {
    lci_buf_append_str(b, "}\n");
    fwrite(b->data, 1, b->len, stdout);
}

static bool plan_has_fast_deferral(const lci_plan_t *plan, lci_mode_t mode) {
    if (!plan || mode != LCI_MODE_FAST || !plan->items) {
        return false;
    }
    for (size_t i = 0; i < plan->item_count; i++) {
        const lci_plan_item_t *it = &plan->items[i];
        if (!it->selected && it->omission_reason &&
            strstr(it->omission_reason, "fast_mode_tier_deferral") != NULL) {
            return true;
        }
        if (!it->selected && it->def && it->def->tier >= 2 && it->def->mandatory) {
            if (it->omission_reason && strcmp(it->omission_reason, "unaffected_by_delta") != 0 &&
                strcmp(it->omission_reason, "host_os_unsupported") != 0) {
                return true;
            }
        }
    }
    return false;
}

static void print_human_non_guarantees(void) {
    printf("  non_guarantees: local CI pass does not guarantee remote multi-OS matrix CI, post-merge concurrent branch compatibility, or production release safety.\n");
}

static void print_human_plan_summary(const char *cmd, lci_mode_t mode, const lci_project_t *proj, const lci_delta_t *delta, const lci_plan_t *plan, const char *gate_status, lci_exit_code_t rc) {
    printf("lci %s [%s] project=%s gate=%s exit=%d\n",
        cmd, lci_mode_str(mode),
        proj && proj->project_name ? proj->project_name : "unknown",
        gate_status, (int)rc);
    if (delta) {
        printf("  delta: base=%s changes=%zu (staged=%zu unstaged=%zu untracked=%zu) global_inv=%s%s\n",
            delta->base_ref[0] ? delta->base_ref : "HEAD",
            delta->change_count,
            delta->staged_count,
            delta->unstaged_count,
            delta->untracked_count,
            delta->global_invalidation ? "yes" : "no",
            delta->merge_base_drift ? " [MERGE_BASE_DRIFT]" : "");
    }
    if (plan) {
        printf("  plan: selected=%zu omitted=%zu critical_path=%llums wall=%.2fms\n",
            plan->selected_count, plan->omitted_count, (unsigned long long)plan->critical_path_ms, plan->total_wall_ms);
        for (size_t i = 0; i < plan->item_count; i++) {
            const lci_plan_item_t *it = &plan->items[i];
            if (!it->selected && it->status == LCI_STATUS_SKIPPED) {
                continue;
            }
            printf("    - %-28s %-10s score=%-5lld wall=%.1fms (%s)\n",
                (it->def && it->def->id) ? it->def->id : "?",
                lci_status_str(it->status),
                (long long)it->priority_score,
                it->wall_ms,
                it->selection_reason ? it->selection_reason : "-");
        }
    }
    print_human_non_guarantees();
}

/* =========================================================================
 * Subcommand Implementations
 * ========================================================================= */

static lci_exit_code_t cmd_init(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                if (opts->json) {
                    emit_error_json("init", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
                } else {
                    fprintf(stderr, "lci init: %s\n", err);
                }
                return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
            }
            continue;
        }
        if (strcmp(argv[i], "--trust") == 0) {
            opts->trust = true;
        } else if (strcmp(argv[i], "--force") == 0) {
            opts->force = true;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for init: %s", argv[i]);
            if (opts->json) {
                emit_error_json("init", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
            } else {
                fprintf(stderr, "lci init: %s\n", err);
            }
            return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
        }
    }

    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));

    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        if (opts->json) {
            emit_error_json("init", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
        } else {
            fprintf(stderr, "lci init: %s\n", err);
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    }

    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        if (opts->json) {
            emit_error_json("init", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err[0] ? err : "Project analysis failed");
        } else {
            fprintf(stderr, "lci init: %s\n", err[0] ? err : "Project analysis failed");
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    }

    if (!lci_project_write_init_config(&proj, opts->trust, opts->force, err, sizeof(err))) {
        if (opts->json) {
            emit_error_json("init", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err[0] ? err : "Failed to write lci.json");
        } else {
            fprintf(stderr, "lci init: %s\n", err[0] ? err : "Failed to write lci.json");
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    }

    if (proj.state_local_dir[0]) {
        lci_mkdir_p(proj.state_local_dir);
    }

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 4096);
        emit_report_envelope_begin(&b, "init", "plan_only", LCI_EXIT_OK, "passed", &proj, NULL, NULL, NULL, NULL, false);
        lci_buf_append_str(&b, ",\"init\":{\"config_path\":");
        lci_buf_append_json_str(&b, proj.config_path);
        lci_buf_append_fmt(&b, ",\"trusted\":%s,\"module_count\":%zu,\"task_count\":%zu,\"languages\":[",
            opts->trust ? "true" : (proj.trusted ? "true" : "false"),
            proj.module_count, proj.task_count);
        for (size_t i = 0; i < proj.detected_language_count; i++) {
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_json_str(&b, proj.detected_languages[i] ? proj.detected_languages[i] : "");
        }
        lci_buf_append_str(&b, "]}");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("Initialized lci config at %s (modules=%zu, tasks=%zu, trusted=%s)\n",
            proj.config_path, proj.module_count, proj.task_count,
            opts->trust ? "true" : (proj.trusted ? "true" : "false"));
    }

    lci_arena_destroy(&arena);
    return LCI_EXIT_OK;
}

static lci_exit_code_t cmd_inspect(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                if (opts->json) {
                    emit_error_json("inspect", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
                } else {
                    fprintf(stderr, "lci inspect: %s\n", err);
                }
                return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
            }
            continue;
        }
        if (strcmp(argv[i], "--base") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --base");
                goto usage_err;
            }
            opts->base_ref = argv[++i];
        } else if (strcmp(argv[i], "--range") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --range");
                goto usage_err;
            }
            opts->range_ref = argv[++i];
        } else {
            snprintf(err, sizeof(err), "Unknown flag for inspect: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    double td0 = lci_now_ms();
    lci_detect_changes(&arena, &proj, opts->base_ref, opts->range_ref, &delta);
    double td1 = lci_now_ms();

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    lci_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.skip_key_hash = true;
    lci_build_plan(&arena, &proj, &host, &delta, &journal, LCI_MODE_FULL, LCI_STRAT_HYBRID_ADAPTIVE, false, false, &plan);
    plan.change_detect_ms = td1 - td0;
    plan.total_wall_ms = lci_now_ms() - t0;

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 8192);
        emit_report_envelope_begin(&b, "inspect", "plan_only", LCI_EXIT_OK, "passed", &proj, &host, &delta, &journal, &plan, false);
        lci_buf_append_str(&b, ",\"project\":{\"name\":");
        lci_buf_append_json_str(&b, proj.project_name ? proj.project_name : "");
        lci_buf_append_str(&b, ",\"repo_root\":");
        lci_buf_append_json_str(&b, proj.repo_root);
        lci_buf_append_fmt(&b, ",\"has_git\":%s,\"is_worktree\":%s,\"trusted\":%s,\"config_loaded\":%s,\"module_count\":%zu,\"task_count\":%zu",
            proj.has_git ? "true" : "false",
            proj.is_worktree ? "true" : "false",
            proj.trusted ? "true" : "false",
            proj.config_loaded_from_file ? "true" : "false",
            proj.module_count, proj.task_count);
        lci_buf_append_str(&b, ",\"toolchain_fingerprint\":");
        lci_buf_append_json_str(&b, proj.toolchain_fingerprint);
        lci_buf_append_str(&b, ",\"detected_languages\":[");
        for (size_t i = 0; i < proj.detected_language_count; i++) {
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_json_str(&b, proj.detected_languages[i] ? proj.detected_languages[i] : "");
        }
        lci_buf_append_str(&b, "],\"advisories\":[");
        for (size_t i = 0; i < proj.advisory_count; i++) {
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_json_str(&b, proj.advisories[i] ? proj.advisories[i] : "");
        }
        lci_buf_append_str(&b, "]}");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("Inspect: %s (git=%s, worktree=%s, trusted=%s, modules=%zu, tasks=%zu)\n",
            proj.project_name ? proj.project_name : "unknown",
            proj.has_git ? "yes" : "no",
            proj.is_worktree ? "yes" : "no",
            proj.trusted ? "yes" : "no",
            proj.module_count, proj.task_count);
        print_human_plan_summary("inspect", LCI_MODE_PLAN_ONLY, &proj, &delta, &plan, "passed", LCI_EXIT_OK);
    }

    lci_arena_destroy(&arena);
    return LCI_EXIT_OK;

usage_err:
    if (opts->json) {
        emit_error_json("inspect", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci inspect: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_doctor(int argc, char **argv, int start_idx, lci_cli_opts_t *opts, const char *argv0) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                if (opts->json) {
                    emit_error_json("doctor", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
                } else {
                    fprintf(stderr, "lci doctor: %s\n", err);
                }
                return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
            }
            continue;
        }
        if (strcmp(argv[i], "--fast") == 0) {
            opts->fast_flag = true;
        } else if (strcmp(argv[i], "--strict") == 0) {
            opts->strict = true;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for doctor: %s", argv[i]);
            if (opts->json) {
                emit_error_json("doctor", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
            } else {
                fprintf(stderr, "lci doctor: %s\n", err);
            }
            return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 32768);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj);

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root[0] ? proj.repo_root : ".", &host);

    bool cfg_ok = lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err));
    char self_exe[512] = {0};
    get_self_exe_path(argv0, self_exe, sizeof(self_exe));
    uint64_t bin_bytes = get_file_bytes(self_exe);
    double bin_kb = (double)bin_bytes / 1024.0;
    bool bin_ok = (bin_bytes <= 10ULL * 1024ULL * 1024ULL);

    lci_storage_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    bool cache_ok = true;
    if (!opts->fast_flag) {
        cache_ok = lci_cache_verify_integrity(&proj, false, &stats);
        size_t saved_corr = stats.corrupted_purged;
        lci_storage_collect_stats(&proj, self_exe, &stats);
        stats.corrupted_purged = saved_corr;
        if (stats.cat1_engine_binary_bytes == 0) {
            stats.cat1_engine_binary_bytes = bin_bytes;
        }
    } else {
        stats.cat1_engine_binary_bytes = bin_bytes;
    }

    bool disk_ok = (host.free_disk_mb >= proj.budgets.min_free_disk_mb);
    bool ram_ok = (host.total_ram_mb > 0);
    bool untrusted_cfg = (proj.config_loaded_from_file && !proj.trusted);

    lci_exit_code_t rc = LCI_EXIT_OK;
    const char *gate_status = "passed";
    if (!cfg_ok) {
        rc = LCI_EXIT_USAGE_OR_CONFIG_ERROR;
        gate_status = "error";
    } else if (opts->strict && (!bin_ok || !disk_ok || !cache_ok || stats.corrupted_purged > 0 || untrusted_cfg)) {
        if (untrusted_cfg || !disk_ok) {
            rc = LCI_EXIT_BLOCKED_OR_UNTRUSTED;
            gate_status = "blocked";
        } else {
            rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
            gate_status = "gate_violation";
        }
    }

    lci_plan_t dummy_plan;
    memset(&dummy_plan, 0, sizeof(dummy_plan));
    dummy_plan.total_wall_ms = lci_now_ms() - t0;
    dummy_plan.optimality_class = "diagnostic_check";
    dummy_plan.strategy_used_label = opts->fast_flag ? "doctor_fast" : "doctor_full";

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 4096);
        emit_report_envelope_begin(&b, "doctor", "plan_only", rc, gate_status, &proj, &host, NULL, NULL, &dummy_plan, false);
        lci_buf_append_str(&b, ",\"doctor\":{");
        lci_buf_append_fmt(&b,
            "\"fast\":%s,\"strict\":%s,\"resident_daemons\":0,"
            "\"binary_size_kb\":%.2f,\"binary_within_budget\":%s,"
            "\"os\":",
            opts->fast_flag ? "true" : "false",
            opts->strict ? "true" : "false",
            bin_kb,
            bin_ok ? "true" : "false");
        lci_buf_append_json_str(&b, host.os_name);
        lci_buf_append_str(&b, ",\"arch\":");
        lci_buf_append_json_str(&b, host.arch_name);
        lci_buf_append_fmt(&b,
            ",\"cpu_cores\":%d,\"total_ram_mb\":%llu,\"avail_ram_mb\":%llu,\"free_disk_mb\":%llu,"
            "\"min_free_disk_mb\":%llu,\"disk_within_budget\":%s,\"ram_within_budget\":%s,\"self_peak_ram_mb\":%.3f,"
            "\"has_git\":%s,\"is_worktree\":%s,\"trusted\":%s,\"config_ok\":%s,"
            "\"cache_integrity_ok\":%s,\"corrupted_entries\":%zu,"
            "\"cat1_engine_binary_bytes\":%llu,\"cat4_target_artifacts_bytes\":%llu,"
            "\"cat5_cache_bytes\":%llu,\"cat5_journal_bytes\":%llu,\"cat5_index_and_runs_bytes\":%llu}",
            host.cpu_cores,
            (unsigned long long)host.total_ram_mb,
            (unsigned long long)host.avail_ram_mb,
            (unsigned long long)host.free_disk_mb,
            (unsigned long long)proj.budgets.min_free_disk_mb,
            disk_ok ? "true" : "false",
            ram_ok ? "true" : "false",
            host.self_peak_ram_mb,
            proj.has_git ? "true" : "false",
            proj.is_worktree ? "true" : "false",
            proj.trusted ? "true" : "false",
            cfg_ok ? "true" : "false",
            cache_ok ? "true" : "false",
            stats.corrupted_purged,
            (unsigned long long)stats.cat1_engine_binary_bytes,
            (unsigned long long)stats.cat4_target_artifacts_bytes,
            (unsigned long long)stats.cat5_cache_bytes,
            (unsigned long long)stats.cat5_journal_bytes,
            (unsigned long long)stats.cat5_index_and_runs_bytes);
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("lci doctor (%s): binary=%.1f KB (%s), cpu=%d, ram=%llu/%llu MB, disk=%llu MB free, git=%s, worktree=%s, trusted=%s, daemons=0\n",
            gate_status, bin_kb, bin_ok ? "ok" : "OVER 10MB",
            host.cpu_cores,
            (unsigned long long)host.avail_ram_mb, (unsigned long long)host.total_ram_mb,
            (unsigned long long)host.free_disk_mb,
            proj.has_git ? "yes" : "no",
            proj.is_worktree ? "yes" : "no",
            proj.trusted ? "yes" : "no");
        print_human_non_guarantees();
    }

    lci_arena_destroy(&arena);
    return rc;
}

static lci_exit_code_t cmd_plan(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--fast") == 0) {
            opts->mode = LCI_MODE_FAST;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--adaptive") == 0) {
            opts->mode = LCI_MODE_ADAPTIVE;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--full") == 0) {
            opts->mode = LCI_MODE_FULL;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--audit") == 0) {
            opts->mode = LCI_MODE_AUDIT;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--strategy") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --strategy");
                goto usage_err;
            }
            const char *sname = argv[++i];
            if (!lci_strategy_from_str(sname, &opts->strategy)) {
                snprintf(err, sizeof(err), "Unknown strategy: %s", sname);
                goto usage_err;
            }
            opts->strategy_explicit = true;
        } else if (strcmp(argv[i], "--no-cache") == 0) {
            opts->no_cache = true;
        } else if (strcmp(argv[i], "--jobs") == 0 || strcmp(argv[i], "-j") == 0) {
            if (i + 1 >= argc || !parse_int_arg(argv[i + 1], &opts->jobs, 1, 256)) {
                snprintf(err, sizeof(err), "Invalid --jobs value (expected 1..256)");
                goto usage_err;
            }
            opts->has_jobs = true;
            i++;
        } else if (strcmp(argv[i], "--timeout-ms") == 0) {
            uint64_t tv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &tv) || tv < 50ULL || tv > 86400000ULL) {
                snprintf(err, sizeof(err), "Invalid --timeout-ms value (expected 50..86400000)");
                goto usage_err;
            }
            opts->timeout_ms = (uint32_t)tv;
            opts->has_timeout = true;
            i++;
        } else if (strcmp(argv[i], "--ram-budget-mb") == 0) {
            uint64_t rv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &rv) || rv < 16ULL) {
                snprintf(err, sizeof(err), "Invalid --ram-budget-mb value (expected >= 16)");
                goto usage_err;
            }
            opts->ram_budget_mb = rv;
            opts->has_ram_budget = true;
            i++;
        } else if (strcmp(argv[i], "--disk-min-mb") == 0) {
            uint64_t dv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &dv)) {
                snprintf(err, sizeof(err), "Invalid --disk-min-mb value (expected >= 0)");
                goto usage_err;
            }
            opts->disk_min_mb = dv;
            opts->has_disk_min = true;
            i++;
        } else if (strcmp(argv[i], "--base") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --base");
                goto usage_err;
            }
            opts->base_ref = argv[++i];
        } else if (strcmp(argv[i], "--range") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --range");
                goto usage_err;
            }
            opts->range_ref = argv[++i];
        } else if (strcmp(argv[i], "--allow-unsound-pts") == 0) {
            opts->allow_unsound_pts = true;
        } else if (strcmp(argv[i], "--sub-package") == 0) {
            opts->sub_package_tests = true;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for plan: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    double td0 = lci_now_ms();
    lci_detect_changes(&arena, &proj, opts->base_ref, opts->range_ref, &delta);
    double td1 = lci_now_ms();

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    /* Hard LCI_MODE_PLAN_ONLY enforcement: never call lci_runner_execute! */
    lci_mode_t plan_mode = opts->mode_explicit ? opts->mode : LCI_MODE_PLAN_ONLY;
    bool use_cache = !opts->no_cache && (plan_mode != LCI_MODE_FULL) && (plan_mode != LCI_MODE_AUDIT);
    if (use_cache) {
        char vrc_dir[640];
        const char *sd = proj.state_shared_dir[0] ? proj.state_shared_dir : proj.state_local_dir;
        snprintf(vrc_dir, sizeof(vrc_dir), "%s/cache/vrc", sd);
        if (!lci_dir_exists(vrc_dir)) {
            use_cache = false;
        }
    }

    lci_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.read_only_cache = true;
    plan.sub_package_tests = opts->sub_package_tests;
    double ts0 = lci_now_ms();
    lci_build_plan(&arena, &proj, &host, &delta, &journal, plan_mode, opts->strategy, use_cache, opts->allow_unsound_pts, &plan);
    double ts1 = lci_now_ms();
    plan.requested_jobs = opts->has_jobs ? opts->jobs : 0;
    plan.timeout_override_ms = opts->has_timeout ? opts->timeout_ms : 0;

    int eff_jobs = 1;
    double dp0 = lci_now_ms();
    lci_dag_and_schedule_prepare(&arena, &proj, &host, &plan, &eff_jobs);
    double dp1 = lci_now_ms();
    (void)eff_jobs;

    plan.change_detect_ms = td1 - td0;
    if (plan.impact_and_select_ms <= 0.0) {
        plan.impact_and_select_ms = ts1 - ts0;
    }
    if (plan.dag_plan_ms <= 0.0) {
        plan.dag_plan_ms = dp1 - dp0;
    }
    plan.execution_wall_ms = 0.0;
    plan.journal_commit_ms = 0.0;
    plan.total_wall_ms = lci_now_ms() - t0;

    lci_exit_code_t rc = plan.has_cycle ? LCI_EXIT_BLOCKED_OR_UNTRUSTED : LCI_EXIT_OK;
    bool fast_defer = plan_has_fast_deferral(&plan, plan_mode);
    const char *gate_status = plan.has_cycle ? "blocked" : (fast_defer ? "fast_partial_only" : "passed");

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 8192 + proj.task_count * 576u);
        emit_report_envelope_begin(&b, "plan", "plan_only", rc, gate_status, &proj, &host, &delta, &journal, &plan, fast_defer);
        lci_buf_append_str(&b, ",\"planned_mode\":");
        lci_buf_append_json_str(&b, lci_mode_str(plan_mode));
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        print_human_plan_summary("plan", plan_mode, &proj, &delta, &plan, gate_status, rc);
    }

    lci_arena_destroy(&arena);
    return rc;

usage_err:
    if (opts->json) {
        emit_error_json("plan", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci plan: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_run(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--fast") == 0) {
            opts->mode = LCI_MODE_FAST;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--adaptive") == 0) {
            opts->mode = LCI_MODE_ADAPTIVE;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--full") == 0) {
            opts->mode = LCI_MODE_FULL;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--audit") == 0) {
            opts->mode = LCI_MODE_AUDIT;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--strategy") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --strategy");
                goto usage_err;
            }
            const char *sname = argv[++i];
            if (!lci_strategy_from_str(sname, &opts->strategy)) {
                snprintf(err, sizeof(err), "Unknown strategy: %s", sname);
                goto usage_err;
            }
            opts->strategy_explicit = true;
        } else if (strcmp(argv[i], "--no-cache") == 0) {
            opts->no_cache = true;
        } else if (strcmp(argv[i], "--jobs") == 0 || strcmp(argv[i], "-j") == 0) {
            if (i + 1 >= argc || !parse_int_arg(argv[i + 1], &opts->jobs, 1, 256)) {
                snprintf(err, sizeof(err), "Invalid --jobs value");
                goto usage_err;
            }
            opts->has_jobs = true;
            i++;
        } else if (strcmp(argv[i], "--timeout-ms") == 0) {
            uint64_t tv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &tv) || tv < 50ULL || tv > 86400000ULL) {
                snprintf(err, sizeof(err), "Invalid --timeout-ms value (expected 50..86400000)");
                goto usage_err;
            }
            opts->timeout_ms = (uint32_t)tv;
            opts->has_timeout = true;
            i++;
        } else if (strcmp(argv[i], "--ram-budget-mb") == 0) {
            uint64_t rv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &rv) || rv < 16ULL) {
                snprintf(err, sizeof(err), "Invalid --ram-budget-mb value (expected >= 16)");
                goto usage_err;
            }
            opts->ram_budget_mb = rv;
            opts->has_ram_budget = true;
            i++;
        } else if (strcmp(argv[i], "--disk-min-mb") == 0) {
            uint64_t dv = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &dv)) {
                snprintf(err, sizeof(err), "Invalid --disk-min-mb value");
                goto usage_err;
            }
            opts->disk_min_mb = dv;
            opts->has_disk_min = true;
            i++;
        } else if (strcmp(argv[i], "--fail-fast") == 0) {
            opts->fail_fast = true;
            opts->keep_going = false;
        } else if (strcmp(argv[i], "--keep-going") == 0) {
            opts->keep_going = true;
            opts->fail_fast = false;
        } else if (strcmp(argv[i], "--base") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --base");
                goto usage_err;
            }
            opts->base_ref = argv[++i];
        } else if (strcmp(argv[i], "--range") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --range");
                goto usage_err;
            }
            opts->range_ref = argv[++i];
        } else if (strcmp(argv[i], "--allow-unsound-pts") == 0) {
            opts->allow_unsound_pts = true;
        } else if (strcmp(argv[i], "--sub-package") == 0) {
            opts->sub_package_tests = true;
        } else if (strcmp(argv[i], "--trace-deps") == 0) {
            opts->trace_deps = true;
        } else if (strcmp(argv[i], "--trust") == 0) {
            opts->trust = true;
        } else if (strcmp(argv[i], "--require-integration-ready") == 0) {
            opts->require_integration_ready = true;
        } else if (strcmp(argv[i], "--require-fresh-base") == 0) {
            opts->require_fresh_base = true;
        } else if (strcmp(argv[i], "--require-all-platforms") == 0) {
            opts->require_all_platforms = true;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for run: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 131072);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    if (opts->has_ram_budget) {
        proj.budgets.max_ram_mb = opts->ram_budget_mb;
    }
    if (opts->has_disk_min) {
        proj.budgets.min_free_disk_mb = opts->disk_min_mb;
    }
    if (opts->has_timeout) {
        proj.budgets.default_timeout_ms = opts->timeout_ms;
    }

    /* Security gate: never execute commands in an untrusted repository unless explicitly trusted */
    if (opts->trust) {
        proj.trusted = true;
    }
    if (!proj.trusted) {
        lci_plan_t blocked_plan;
        memset(&blocked_plan, 0, sizeof(blocked_plan));
        blocked_plan.mode = opts->mode;
        blocked_plan.strategy = opts->strategy;
        blocked_plan.optimality_class = "safety_halted";
        blocked_plan.strategy_used_label = lci_strategy_str(opts->strategy);
        blocked_plan.total_wall_ms = lci_now_ms() - t0;
        if (opts->json) {
            lci_buf_t b;
            lci_buf_init(&b, 4096);
            emit_report_envelope_begin(&b, "run", lci_mode_str(opts->mode), LCI_EXIT_BLOCKED_OR_UNTRUSTED,
                "blocked", &proj, &host, NULL, NULL, &blocked_plan, false);
            lci_buf_append_str(&b, ",\"block_reason\":\"untrusted_repo_command_blocked\"");
            emit_report_envelope_end(&b);
            lci_buf_free(&b);
        } else {
            fprintf(stderr, "lci run: blocked (untrusted_repo_command_blocked; pass --trust on lci init or set trusted: true in lci.json)\n");
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
    }

    /* Low-disk circuit breaker with emergency non-destructive GC */
    if (host.free_disk_mb < proj.budgets.min_free_disk_mb) {
        lci_storage_stats_t gc_st;
        memset(&gc_st, 0, sizeof(gc_st));
        lci_storage_run_gc(&arena, &proj, proj.budgets.max_cache_mb, proj.budgets.max_journal_mb, true, &gc_st);
        lci_query_host_info(proj.repo_root, &host);
        if (host.free_disk_mb < proj.budgets.min_free_disk_mb) {
            lci_plan_t disk_plan;
            memset(&disk_plan, 0, sizeof(disk_plan));
            disk_plan.mode = opts->mode;
            disk_plan.strategy = opts->strategy;
            disk_plan.disk_breaker_tripped = true;
            disk_plan.optimality_class = "safety_halted";
            disk_plan.strategy_used_label = lci_strategy_str(opts->strategy);
            disk_plan.total_wall_ms = lci_now_ms() - t0;
            if (proj.task_count > 0) {
                disk_plan.items = (lci_plan_item_t *)lci_arena_alloc(&arena, proj.task_count * sizeof(lci_plan_item_t));
                disk_plan.item_count = proj.task_count;
                for (size_t i = 0; i < proj.task_count; i++) {
                    disk_plan.items[i].task_idx = i;
                    disk_plan.items[i].def = &proj.tasks[i];
                    disk_plan.items[i].selected = true;
                    disk_plan.items[i].status = LCI_STATUS_BLOCKED;
                    disk_plan.items[i].selection_reason = "disk_circuit_breaker";
                    disk_plan.items[i].failure_reason = "insufficient_disk_budget";
                }
                disk_plan.selected_count = proj.task_count;
            }
            if (opts->json) {
                lci_buf_t b;
                lci_buf_init(&b, 4096);
                emit_report_envelope_begin(&b, "run", lci_mode_str(opts->mode), LCI_EXIT_BLOCKED_OR_UNTRUSTED,
                    "blocked", &proj, &host, NULL, NULL, &disk_plan, false);
                lci_buf_append_fmt(&b, ",\"block_reason\":\"insufficient_disk_budget\",\"free_disk_mb\":%llu,\"required_disk_mb\":%llu",
                    (unsigned long long)host.free_disk_mb, (unsigned long long)proj.budgets.min_free_disk_mb);
                emit_report_envelope_end(&b);
                lci_buf_free(&b);
            } else {
                fprintf(stderr, "lci run: blocked (insufficient_disk_budget: free=%llu MB < min=%llu MB)\n",
                    (unsigned long long)host.free_disk_mb, (unsigned long long)proj.budgets.min_free_disk_mb);
            }
            lci_arena_destroy(&arena);
            return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
        }
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    double td0 = lci_now_ms();
    lci_detect_changes(&arena, &proj, opts->base_ref, opts->range_ref, &delta);
    double td1 = lci_now_ms();

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    if (opts->require_fresh_base && delta.merge_base_drift) {
        lci_plan_t stale_plan;
        memset(&stale_plan, 0, sizeof(stale_plan));
        stale_plan.mode = opts->mode;
        stale_plan.strategy = opts->strategy;
        stale_plan.change_detect_ms = td1 - td0;
        stale_plan.total_wall_ms = lci_now_ms() - t0;
        if (opts->json) {
            lci_buf_t b;
            lci_buf_init(&b, 4096);
            emit_report_envelope_begin(&b, "run", lci_mode_str(opts->mode), LCI_EXIT_STALE_OR_TOCTOU_DRIFT,
                "stale_base_drift", &proj, &host, &delta, &journal, &stale_plan, false);
            emit_report_envelope_end(&b);
            lci_buf_free(&b);
        } else {
            fprintf(stderr, "lci run: stale merge-base drift detected under --require-fresh-base\n");
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_STALE_OR_TOCTOU_DRIFT;
    }

    /* Handle --audit mode specially: run Adaptive (no cache) then Full on remaining tasks */
    size_t audit_discrepancies = 0;
    size_t audit_adaptive_selected = 0;
    size_t audit_full_selected = 0;
    size_t audit_remaining_checked = 0;

    lci_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.sub_package_tests = opts->sub_package_tests;
    plan.trace_deps = opts->trace_deps;
    bool use_cache = !opts->no_cache && (opts->mode != LCI_MODE_FULL) && (opts->mode != LCI_MODE_AUDIT);
    lci_mode_t initial_mode = (opts->mode == LCI_MODE_AUDIT) ? LCI_MODE_ADAPTIVE : opts->mode;

    double ts0 = lci_now_ms();
    lci_build_plan(&arena, &proj, &host, &delta, &journal, initial_mode, opts->strategy, use_cache, opts->allow_unsound_pts, &plan);
    double ts1 = lci_now_ms();

    plan.fail_fast = opts->fail_fast;
    plan.requested_jobs = opts->has_jobs ? opts->jobs : 0;
    plan.timeout_override_ms = opts->has_timeout ? opts->timeout_ms : 0;

    int eff_jobs = 1;
    double dp0 = lci_now_ms();
    lci_dag_and_schedule_prepare(&arena, &proj, &host, &plan, &eff_jobs);
    double dp1 = lci_now_ms();

    plan.change_detect_ms = td1 - td0;
    if (plan.impact_and_select_ms <= 0.0) {
        plan.impact_and_select_ms = ts1 - ts0;
    }
    if (plan.dag_plan_ms <= 0.0) {
        plan.dag_plan_ms = dp1 - dp0;
    }

    if (plan.has_cycle) {
        plan.total_wall_ms = lci_now_ms() - t0;
        if (opts->json) {
            lci_buf_t b;
            lci_buf_init(&b, 4096);
            emit_report_envelope_begin(&b, "run", lci_mode_str(opts->mode), LCI_EXIT_BLOCKED_OR_UNTRUSTED,
                "blocked", &proj, &host, &delta, &journal, &plan, false);
            lci_buf_append_str(&b, ",\"block_reason\":\"dag_cycle_detected\"");
            emit_report_envelope_end(&b);
            lci_buf_free(&b);
        } else {
            fprintf(stderr, "lci run: blocked (DAG cycle detected)\n");
        }
        lci_arena_destroy(&arena);
        return LCI_EXIT_BLOCKED_OR_UNTRUSTED;
    }

    double ex0 = lci_now_ms();
    lci_exit_code_t rc = lci_runner_execute(&arena, &proj, &host, &delta, &plan, eff_jobs);
    double ex1 = lci_now_ms();
    if (plan.execution_wall_ms <= 0.0) {
        plan.execution_wall_ms = ex1 - ex0;
    }

    if (opts->mode == LCI_MODE_AUDIT && rc != LCI_EXIT_BLOCKED_OR_UNTRUSTED && rc != LCI_EXIT_STALE_OR_TOCTOU_DRIFT) {
        audit_adaptive_selected = plan.selected_count;
        /* Count candidate tasks omitted by Adaptive */
        size_t remaining_cands = 0;
        for (size_t i = 0; i < plan.item_count; i++) {
            if (!plan.items[i].selected) {
                remaining_cands++;
            }
        }

        if (remaining_cands > 0) {
            lci_plan_t full_plan;
            memset(&full_plan, 0, sizeof(full_plan));
            lci_build_plan(&arena, &proj, &host, &delta, &journal, LCI_MODE_FULL, opts->strategy, false, opts->allow_unsound_pts, &full_plan);
            full_plan.fail_fast = opts->fail_fast;
            full_plan.requested_jobs = opts->has_jobs ? opts->jobs : 0;
            full_plan.timeout_override_ms = opts->has_timeout ? opts->timeout_ms : 0;

            int full_jobs = 1;
            lci_dag_and_schedule_prepare(&arena, &proj, &host, &full_plan, &full_jobs);
            audit_full_selected = full_plan.selected_count;

            /* Execute Full to compare outcomes on tasks omitted by Adaptive */
            double fex0 = lci_now_ms();
            lci_exit_code_t full_rc = lci_runner_execute(&arena, &proj, &host, &delta, &full_plan, full_jobs);
            double fex1 = lci_now_ms();
            plan.execution_wall_ms += (fex1 - fex0);

            size_t checked_cnt = 0;
            for (size_t i = 0; i < full_plan.item_count && i < plan.item_count; i++) {
                if (!plan.items[i].selected && full_plan.items[i].selected) {
                    checked_cnt++;
                    lci_status_t fst = full_plan.items[i].status;
                    if (fst == LCI_STATUS_FAILED || fst == LCI_STATUS_TIMED_OUT || fst == LCI_STATUS_UNKNOWN) {
                        audit_discrepancies++;
                    }
                    /* Record full execution result back into reported item */
                    plan.items[i] = full_plan.items[i];
                    plan.items[i].selection_reason = "audit_full_verification";
                }
            }
            audit_remaining_checked = checked_cnt;

            if (full_plan.toctou_drift_detected || full_rc == LCI_EXIT_STALE_OR_TOCTOU_DRIFT) {
                plan.toctou_drift_detected = true;
                rc = LCI_EXIT_STALE_OR_TOCTOU_DRIFT;
            } else if (audit_discrepancies > 0) {
                rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
            } else if (full_rc != LCI_EXIT_OK && rc == LCI_EXIT_OK) {
                rc = full_rc;
            }
            plan.mode = LCI_MODE_AUDIT;
        } else {
            audit_remaining_checked = 0;
            audit_full_selected = plan.selected_count;
            plan.mode = LCI_MODE_AUDIT;
        }
    }

    bool fast_defer = plan_has_fast_deferral(&plan, opts->mode);

    /* Commit to Listener if not blocked/TOCTOU; only advance env/non-git baseline on clean full/adaptive pass */
    if (rc != LCI_EXIT_BLOCKED_OR_UNTRUSTED && rc != LCI_EXIT_STALE_OR_TOCTOU_DRIFT && !plan.toctou_drift_detected) {
        if (plan.journal_commit_ms <= 0.0) {
            double jc0 = lci_now_ms();
            lci_listener_commit_run(&arena, &proj, &delta, &plan);
            plan.journal_commit_ms = lci_now_ms() - jc0;
        }
        if (rc == LCI_EXIT_OK && !fast_defer) {
            lci_commit_change_baseline(&proj);
        }
    }

    const char *gate_status = "passed";

    if (plan.toctou_drift_detected || rc == LCI_EXIT_STALE_OR_TOCTOU_DRIFT) {
        rc = LCI_EXIT_STALE_OR_TOCTOU_DRIFT;
        gate_status = "unknown_toctou_drift";
    } else if (plan.disk_breaker_tripped || plan.has_cycle) {
        rc = LCI_EXIT_BLOCKED_OR_UNTRUSTED;
        gate_status = "blocked";
    } else if (opts->require_all_platforms && has_cross_platform_unsupported(&proj, &host, &plan)) {
        rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
        gate_status = "unsupported_platform_gate";
    } else if (rc == LCI_EXIT_BLOCKED_OR_UNTRUSTED) {
        gate_status = "blocked";
    } else if (opts->mode == LCI_MODE_AUDIT && audit_discrepancies > 0) {
        rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
        gate_status = "audit_violation";
    } else if (rc == LCI_EXIT_VERIFICATION_FAILED) {
        gate_status = "failed";
    } else if (rc == LCI_EXIT_GATE_OR_AUDIT_VIOLATION) {
        gate_status = "gate_violation";
    } else if (fast_defer) {
        gate_status = "fast_partial_only";
        if (opts->require_integration_ready) {
            rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
        }
    }

    plan.total_wall_ms = lci_now_ms() - t0;

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 16384 + proj.task_count * 640u);
        emit_report_envelope_begin(&b, "run", lci_mode_str(opts->mode), rc, gate_status, &proj, &host, &delta, &journal, &plan, fast_defer);
        if (opts->mode == LCI_MODE_AUDIT) {
            lci_buf_append_fmt(&b,
                ",\"audit_discrepancies\":%zu,\"audit_summary\":{\"adaptive_selected\":%zu,\"full_selected\":%zu,\"remaining_checked\":%zu,\"discrepancies\":%zu}",
                audit_discrepancies, audit_adaptive_selected, audit_full_selected, audit_remaining_checked, audit_discrepancies);
        }
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        print_human_plan_summary("run", opts->mode, &proj, &delta, &plan, gate_status, rc);
        if (opts->mode == LCI_MODE_AUDIT) {
            printf("  audit: adaptive=%zu full=%zu remaining=%zu discrepancies=%zu\n",
                audit_adaptive_selected, audit_full_selected, audit_remaining_checked, audit_discrepancies);
        }
    }

    lci_arena_destroy(&arena);
    return rc;

usage_err:
    if (opts->json) {
        emit_error_json("run", lci_mode_str(opts->mode), LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci run: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_explain(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--fast") == 0) {
            opts->mode = LCI_MODE_FAST;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--adaptive") == 0) {
            opts->mode = LCI_MODE_ADAPTIVE;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--full") == 0) {
            opts->mode = LCI_MODE_FULL;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--audit") == 0) {
            opts->mode = LCI_MODE_AUDIT;
            opts->mode_explicit = true;
        } else if (strcmp(argv[i], "--strategy") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --strategy");
                goto usage_err;
            }
            const char *sname = argv[++i];
            if (!lci_strategy_from_str(sname, &opts->strategy)) {
                snprintf(err, sizeof(err), "Unknown strategy: %s", sname);
                goto usage_err;
            }
            opts->strategy_explicit = true;
        } else if (strcmp(argv[i], "--no-cache") == 0) {
            opts->no_cache = true;
        } else if (strcmp(argv[i], "--allow-unsound-pts") == 0) {
            opts->allow_unsound_pts = true;
        } else if (strcmp(argv[i], "--base") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --base");
                goto usage_err;
            }
            opts->base_ref = argv[++i];
        } else if (strcmp(argv[i], "--range") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --range");
                goto usage_err;
            }
            opts->range_ref = argv[++i];
        } else if (argv[i][0] != '-' && !opts->explain_task_id) {
            opts->explain_task_id = argv[i];
        } else {
            snprintf(err, sizeof(err), "Unknown argument for explain: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    double td0 = lci_now_ms();
    lci_detect_changes(&arena, &proj, opts->base_ref, opts->range_ref, &delta);
    double td1 = lci_now_ms();

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    lci_mode_t exp_mode = opts->mode_explicit ? opts->mode : LCI_MODE_ADAPTIVE;
    bool use_cache = !opts->no_cache && (exp_mode != LCI_MODE_FULL) && (exp_mode != LCI_MODE_AUDIT);
    if (use_cache) {
        char vrc_dir[640];
        const char *sd = proj.state_shared_dir[0] ? proj.state_shared_dir : proj.state_local_dir;
        snprintf(vrc_dir, sizeof(vrc_dir), "%s/cache/vrc", sd);
        if (!lci_dir_exists(vrc_dir)) {
            use_cache = false;
        }
    }

    lci_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.read_only_cache = true;
    lci_build_plan(&arena, &proj, &host, &delta, &journal, exp_mode, opts->strategy, use_cache, opts->allow_unsound_pts, &plan);
    int eff_jobs = 1;
    lci_dag_and_schedule_prepare(&arena, &proj, &host, &plan, &eff_jobs);
    (void)eff_jobs;

    plan.change_detect_ms = td1 - td0;
    plan.total_wall_ms = lci_now_ms() - t0;

    if (opts->explain_task_id) {
        if (lci_project_find_task(&proj, opts->explain_task_id) < 0) {
            snprintf(err, sizeof(err), "Unknown task_id: %s", opts->explain_task_id);
            lci_arena_destroy(&arena);
            goto usage_err;
        }
    }

    lci_exit_code_t exp_rc = plan.has_cycle ? LCI_EXIT_BLOCKED_OR_UNTRUSTED : LCI_EXIT_OK;
    const char *exp_gate = plan.has_cycle ? "blocked" : "passed";

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 8192 + proj.task_count * 768u);
        emit_report_envelope_begin(&b, "explain", "plan_only", exp_rc, exp_gate, &proj, &host, &delta, &journal, &plan, false);
        lci_buf_append_str(&b, ",\"explanations\":[");
        bool first = true;
        for (size_t i = 0; i < plan.item_count; i++) {
            const lci_plan_item_t *it = &plan.items[i];
            const char *tid = (it->def && it->def->id) ? it->def->id : "";
            if (opts->explain_task_id && strcmp(tid, opts->explain_task_id) != 0) {
                continue;
            }
            if (!first) {
                lci_buf_append_char(&b, ',');
            }
            first = false;
            lci_buf_append_str(&b, "{\"task_id\":");
            lci_buf_append_json_str(&b, tid);
            lci_buf_append_fmt(&b, ",\"selected\":%s,\"status\":", it->selected ? "true" : "false");
            lci_buf_append_json_str(&b, lci_status_str(it->status));
            lci_buf_append_str(&b, ",\"impact_confidence\":");
            lci_buf_append_json_str(&b, lci_confidence_str(it->impact_confidence));
            lci_buf_append_str(&b, ",\"reason\":");
            lci_buf_append_json_str(&b, it->selected
                ? (it->selection_reason ? it->selection_reason : "selected")
                : (it->omission_reason ? it->omission_reason : "unaffected_by_delta"));
            lci_buf_append_str(&b, ",\"dep_chain\":");
            lci_buf_append_json_str(&b, it->dep_chain_desc ? it->dep_chain_desc : "");
            lci_buf_append_str(&b, ",\"cache_policy\":");
            lci_buf_append_json_str(&b, it->def ? task_policy_str(it->def->cache_policy) : "hermetic_deterministic");
            lci_buf_append_fmt(&b, ",\"priority_score\":%lld,\"bottom_level_ms\":%llu",
                (long long)it->priority_score, (unsigned long long)it->bottom_level_ms);
            lci_buf_append_str(&b, ",\"non_guaranteed_scope\":");
            lci_buf_append_json_str(&b, it->non_guaranteed_scope ? it->non_guaranteed_scope : "Remote multi-OS matrix and undeclared side effects");
            lci_buf_append_char(&b, '}');
        }
        lci_buf_append_str(&b, "]");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        for (size_t i = 0; i < plan.item_count; i++) {
            const lci_plan_item_t *it = &plan.items[i];
            const char *tid = (it->def && it->def->id) ? it->def->id : "";
            if (opts->explain_task_id && strcmp(tid, opts->explain_task_id) != 0) {
                continue;
            }
            printf("%s: selected=%s status=%s confidence=%s score=%lld\n",
                tid,
                it->selected ? "yes" : "no",
                lci_status_str(it->status),
                lci_confidence_str(it->impact_confidence),
                (long long)it->priority_score);
            printf("  reason: %s\n", it->selected
                ? (it->selection_reason ? it->selection_reason : "-")
                : (it->omission_reason ? it->omission_reason : "-"));
            if (it->dep_chain_desc && it->dep_chain_desc[0]) {
                printf("  deps: %s\n", it->dep_chain_desc);
            }
        }
        print_human_non_guarantees();
    }

    lci_arena_destroy(&arena);
    return exp_rc;

usage_err:
    if (opts->json) {
        emit_error_json("explain", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci explain: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_graph(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--format") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, sizeof(err), "Missing argument for --format");
                goto usage_err;
            }
            opts->format = argv[++i];
            if (strcmp(opts->format, "json") != 0 && strcmp(opts->format, "dot") != 0) {
                snprintf(err, sizeof(err), "Invalid --format '%s' (expected json or dot)", opts->format);
                goto usage_err;
            }
        } else {
            snprintf(err, sizeof(err), "Unknown flag for graph: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    lci_detect_changes(&arena, &proj, opts->base_ref, opts->range_ref, &delta);

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    lci_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.skip_key_hash = true;
    lci_build_plan(&arena, &proj, &host, &delta, &journal, LCI_MODE_FULL, LCI_STRAT_HYBRID_ADAPTIVE, false, false, &plan);
    int eff_jobs = 1;
    lci_dag_and_schedule_prepare(&arena, &proj, &host, &plan, &eff_jobs);
    (void)eff_jobs;
    plan.total_wall_ms = lci_now_ms() - t0;

    bool emit_dot = (opts->format && strcmp(opts->format, "dot") == 0 && !opts->json);
    lci_exit_code_t rc = plan.has_cycle ? LCI_EXIT_BLOCKED_OR_UNTRUSTED : LCI_EXIT_OK;
    const char *gate_status = plan.has_cycle ? "blocked" : "passed";

    if (emit_dot) {
        printf("// lci graph (has_cycle=%s, critical_path_ms=%llu)\n",
            plan.has_cycle ? "true" : "false", (unsigned long long)plan.critical_path_ms);
        printf("digraph lci_graph {\n");
        printf("  rankdir=LR;\n");
        for (size_t i = 0; i < proj.module_count; i++) {
            const lci_module_t *m = &proj.modules[i];
            printf("  \"mod:%s\" [shape=box, label=\"mod:%s (%s)\"];\n",
                m->id ? m->id : "?", m->id ? m->id : "?", m->language ? m->language : "?");
            for (size_t d = 0; d < m->dep_count; d++) {
                printf("  \"mod:%s\" -> \"mod:%s\" [style=dashed];\n",
                    m->deps[d] ? m->deps[d] : "?", m->id ? m->id : "?");
            }
        }
        for (size_t i = 0; i < proj.task_count; i++) {
            const lci_task_def_t *td = &proj.tasks[i];
            printf("  \"%s\" [label=\"%s\\n(tier=%d, est=%ums)\"];\n",
                td->id ? td->id : "?", td->id ? td->id : "?", td->tier, td->est_ms);
            for (size_t d = 0; d < td->dep_count; d++) {
                printf("  \"%s\" -> \"%s\";\n",
                    td->deps[d] ? td->deps[d] : "?", td->id ? td->id : "?");
            }
        }
        printf("}\n");
    } else if (opts->json || (opts->format && strcmp(opts->format, "json") == 0)) {
        lci_buf_t b;
        lci_buf_init(&b, 8192 + (proj.module_count + proj.task_count) * 512u);
        emit_report_envelope_begin(&b, "graph", "plan_only", rc, gate_status, &proj, &host, &delta, &journal, &plan, false);
        lci_buf_append_fmt(&b, ",\"graph\":{\"has_cycle\":%s,\"critical_path_ms\":%llu,\"modules\":[",
            plan.has_cycle ? "true" : "false", (unsigned long long)plan.critical_path_ms);
        for (size_t i = 0; i < proj.module_count; i++) {
            const lci_module_t *m = &proj.modules[i];
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_str(&b, "{\"id\":");
            lci_buf_append_json_str(&b, m->id ? m->id : "");
            lci_buf_append_str(&b, ",\"path\":");
            lci_buf_append_json_str(&b, m->path ? m->path : "");
            lci_buf_append_str(&b, ",\"language\":");
            lci_buf_append_json_str(&b, m->language ? m->language : "");
            lci_buf_append_str(&b, ",\"dep_confidence\":");
            lci_buf_append_json_str(&b, lci_confidence_str(m->dep_confidence));
            lci_buf_append_str(&b, ",\"deps\":[");
            for (size_t d = 0; d < m->dep_count; d++) {
                if (d > 0) {
                    lci_buf_append_char(&b, ',');
                }
                lci_buf_append_json_str(&b, m->deps[d] ? m->deps[d] : "");
            }
            lci_buf_append_str(&b, "]}");
        }
        lci_buf_append_str(&b, "],\"tasks\":[");
        for (size_t i = 0; i < proj.task_count; i++) {
            const lci_task_def_t *td = &proj.tasks[i];
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_str(&b, "{\"id\":");
            lci_buf_append_json_str(&b, td->id ? td->id : "");
            lci_buf_append_str(&b, ",\"module\":");
            lci_buf_append_json_str(&b, td->module_id ? td->module_id : "");
            lci_buf_append_str(&b, ",\"category\":");
            lci_buf_append_json_str(&b, td->category ? td->category : "");
            lci_buf_append_fmt(&b, ",\"tier\":%d,\"est_ms\":%u,\"deps\":[", td->tier, td->est_ms);
            for (size_t d = 0; d < td->dep_count; d++) {
                if (d > 0) {
                    lci_buf_append_char(&b, ',');
                }
                lci_buf_append_json_str(&b, td->deps[d] ? td->deps[d] : "");
            }
            lci_buf_append_str(&b, "]}");
        }
        lci_buf_append_str(&b, "],\"topo_order\":[");
        if (plan.topo_order && !plan.has_cycle) {
            for (size_t i = 0; i < plan.selected_count; i++) {
                if (i > 0) {
                    lci_buf_append_char(&b, ',');
                }
                size_t tidx = plan.topo_order[i];
                const char *tid = (tidx < proj.task_count && proj.tasks[tidx].id) ? proj.tasks[tidx].id : "";
                lci_buf_append_json_str(&b, tid);
            }
        }
        lci_buf_append_str(&b, "]}");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("Graph: modules=%zu tasks=%zu has_cycle=%s critical_path=%llums\n",
            proj.module_count, proj.task_count, plan.has_cycle ? "true" : "false", (unsigned long long)plan.critical_path_ms);
    }

    lci_arena_destroy(&arena);
    return rc;

usage_err:
    if (opts->json) {
        emit_error_json("graph", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci graph: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_history(int argc, char **argv, int start_idx, lci_cli_opts_t *opts) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--flaky-only") == 0) {
            opts->flaky_only = true;
        } else if (strcmp(argv[i], "--limit") == 0) {
            if (i + 1 >= argc || !parse_int_arg(argv[i + 1], &opts->limit, 1, 1000000)) {
                snprintf(err, sizeof(err), "Invalid --limit value");
                goto usage_err;
            }
            i++;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for history: %s", argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    lci_detect_changes(&arena, &proj, NULL, NULL, &delta);

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    lci_plan_t dummy_plan;
    memset(&dummy_plan, 0, sizeof(dummy_plan));
    dummy_plan.optimality_class = "history_query";
    dummy_plan.strategy_used_label = "journal_rollup";
    dummy_plan.total_wall_ms = lci_now_ms() - t0;

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 8192);
        emit_report_envelope_begin(&b, "history", "plan_only", LCI_EXIT_OK, "passed", &proj, &host, &delta, &journal, &dummy_plan, false);
        lci_buf_append_str(&b, ",\"history\":{\"freshness\":");
        lci_buf_append_json_str(&b, journal.freshness_state ? journal.freshness_state : "cold_empty");
        lci_buf_append_fmt(&b, ",\"compacted_runs\":%u,\"segments_folded_now\":%u,\"last_journal_epoch_s\":%lld,\"last_journal_head_sha\":",
            journal.compacted_runs, journal.segments_folded_now, (long long)journal.last_journal_epoch_s);
        lci_buf_append_json_str(&b, journal.last_journal_head_sha);
        lci_buf_append_fmt(&b, ",\"total_entries\":%zu,\"entries\":[", journal.count);
        size_t emitted = 0;
        for (size_t i = 0; i < journal.count; i++) {
            const lci_task_hist_t *e = &journal.entries[i];
            if (opts->flaky_only && !e->flaky_candidate) {
                continue;
            }
            if (opts->limit > 0 && emitted >= (size_t)opts->limit) {
                break;
            }
            if (emitted > 0) {
                lci_buf_append_char(&b, ',');
            }
            emitted++;
            lci_buf_append_str(&b, "{\"task_id\":");
            lci_buf_append_json_str(&b, e->task_id ? e->task_id : "");
            lci_buf_append_fmt(&b,
                ",\"runs\":%u,\"failures\":%u,\"ewma_wall_ms\":%.3f,\"ewma_cpu_ms\":%.3f,\"max_ram_mb\":%.3f,"
                "\"last_epoch_s\":%lld,\"same_hash_flips\":%u,\"consecutive_failures\":%u,\"flaky_candidate\":%s,\"last_head_sha\":",
                e->runs, e->failures, e->ewma_wall_ms, e->ewma_cpu_ms, e->max_ram_mb,
                (long long)e->last_epoch_s, e->same_hash_flips, e->consecutive_failures,
                e->flaky_candidate ? "true" : "false");
            lci_buf_append_json_str(&b, e->last_head_sha);
            lci_buf_append_str(&b, ",\"last_failure_reason\":");
            if (e->last_failure_reason && e->last_failure_reason[0]) {
                lci_buf_append_json_str(&b, e->last_failure_reason);
            } else {
                lci_buf_append_str(&b, "null");
            }
            lci_buf_append_char(&b, '}');
        }
        lci_buf_append_str(&b, "]}");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("History: freshness=%s compacted_runs=%u entries=%zu\n",
            journal.freshness_state ? journal.freshness_state : "cold_empty",
            journal.compacted_runs, journal.count);
        size_t shown = 0;
        for (size_t i = 0; i < journal.count; i++) {
            const lci_task_hist_t *e = &journal.entries[i];
            if (opts->flaky_only && !e->flaky_candidate) {
                continue;
            }
            if (opts->limit > 0 && shown >= (size_t)opts->limit) {
                break;
            }
            shown++;
            printf("  - %-28s runs=%u fails=%u ewma=%.1fms flaky=%s\n",
                e->task_id ? e->task_id : "?", e->runs, e->failures, e->ewma_wall_ms,
                e->flaky_candidate ? "yes" : "no");
        }
    }

    lci_arena_destroy(&arena);
    return LCI_EXIT_OK;

usage_err:
    if (opts->json) {
        emit_error_json("history", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci history: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

static lci_exit_code_t cmd_cache(int argc, char **argv, int start_idx, lci_cli_opts_t *opts, const char *argv0) {
    char err[512] = {0};
    if (start_idx >= argc) {
        snprintf(err, sizeof(err), "Missing cache subcommand (expected stats, verify, or gc)");
        goto usage_err;
    }

    /* Find cache subcommand (allow global flags before it) */
    int i = start_idx;
    while (i < argc && is_global_flag_name(argv[i])) {
        if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
            goto usage_err;
        }
        i++;
    }
    if (i >= argc) {
        snprintf(err, sizeof(err), "Missing cache subcommand (expected stats, verify, or gc)");
        goto usage_err;
    }
    opts->cache_subcmd = argv[i++];
    if (strcmp(opts->cache_subcmd, "stats") != 0 &&
        strcmp(opts->cache_subcmd, "verify") != 0 &&
        strcmp(opts->cache_subcmd, "gc") != 0) {
        snprintf(err, sizeof(err), "Unknown cache subcommand: %s", opts->cache_subcmd);
        goto usage_err;
    }

    for (; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--repair") == 0 && strcmp(opts->cache_subcmd, "verify") == 0) {
            opts->repair = true;
        } else if (strcmp(argv[i], "--aggressive") == 0 && strcmp(opts->cache_subcmd, "gc") == 0) {
            opts->aggressive = true;
        } else if (strcmp(argv[i], "--max-cache-mb") == 0 && strcmp(opts->cache_subcmd, "gc") == 0) {
            uint64_t v = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &v)) {
                snprintf(err, sizeof(err), "Invalid --max-cache-mb value");
                goto usage_err;
            }
            opts->max_cache_mb = v;
            opts->has_max_cache = true;
            i++;
        } else if (strcmp(argv[i], "--max-journal-mb") == 0 && strcmp(opts->cache_subcmd, "gc") == 0) {
            uint64_t v = 0;
            if (i + 1 >= argc || !parse_u64_arg(argv[i + 1], &v)) {
                snprintf(err, sizeof(err), "Invalid --max-journal-mb value");
                goto usage_err;
            }
            opts->max_journal_mb = v;
            opts->has_max_journal = true;
            i++;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for cache %s: %s", opts->cache_subcmd, argv[i]);
            goto usage_err;
        }
    }

    double t0 = lci_now_ms();
    lci_arena_t arena;
    lci_arena_init(&arena, 32768);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    char self_exe[512] = {0};
    get_self_exe_path(argv0, self_exe, sizeof(self_exe));
    lci_storage_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    lci_exit_code_t rc = LCI_EXIT_OK;
    const char *gate_status = "passed";
    bool verify_ok = true;

    if (strcmp(opts->cache_subcmd, "stats") == 0) {
        lci_storage_collect_stats(&proj, self_exe, &stats);
    } else if (strcmp(opts->cache_subcmd, "verify") == 0) {
        verify_ok = lci_cache_verify_integrity(&proj, opts->repair, &stats);
        size_t saved_corrupted = stats.corrupted_purged;
        lci_storage_collect_stats(&proj, self_exe, &stats);
        stats.corrupted_purged = saved_corrupted;
        if (!verify_ok || (!opts->repair && stats.corrupted_purged > 0)) {
            rc = LCI_EXIT_GATE_OR_AUDIT_VIOLATION;
            gate_status = "gate_violation";
        }
    } else {
        uint64_t max_c = opts->has_max_cache ? opts->max_cache_mb : proj.budgets.max_cache_mb;
        uint64_t max_j = opts->has_max_journal ? opts->max_journal_mb : proj.budgets.max_journal_mb;
        lci_storage_run_gc(&arena, &proj, max_c, max_j, opts->aggressive, &stats);
        size_t saved_evicted = stats.evicted_count;
        uint64_t saved_reclaimed = stats.reclaimed_bytes;
        double saved_gc_ms = stats.gc_wall_ms;
        lci_storage_collect_stats(&proj, self_exe, &stats);
        stats.evicted_count = saved_evicted;
        stats.reclaimed_bytes = saved_reclaimed;
        stats.gc_wall_ms = saved_gc_ms;
    }

    lci_plan_t dummy_plan;
    memset(&dummy_plan, 0, sizeof(dummy_plan));
    dummy_plan.optimality_class = "storage_management";
    dummy_plan.strategy_used_label = opts->cache_subcmd;
    dummy_plan.total_wall_ms = lci_now_ms() - t0;

    char full_cmd[64];
    snprintf(full_cmd, sizeof(full_cmd), "cache %s", opts->cache_subcmd);

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 4096);
        emit_report_envelope_begin(&b, full_cmd, "plan_only", rc, gate_status, &proj, &host, NULL, NULL, &dummy_plan, false);
        lci_buf_append_fmt(&b,
            ",\"cache\":{\"subcommand\":\"%s\",\"verify_ok\":%s,\"repair\":%s,\"aggressive\":%s,"
            "\"cat1_engine_binary_bytes\":%llu,\"cat4_target_artifacts_bytes\":%llu,"
            "\"cat5_cache_bytes\":%llu,\"cat5_journal_bytes\":%llu,\"cat5_index_and_runs_bytes\":%llu,"
            "\"vrc_entry_count\":%zu,\"journal_segment_count\":%zu,\"total_saved_ms\":%llu,"
            "\"corrupted_purged\":%zu,\"evicted_count\":%zu,\"reclaimed_bytes\":%llu,\"gc_wall_ms\":%.3f,"
            "\"max_cache_mb\":%llu,\"max_journal_mb\":%llu}",
            opts->cache_subcmd,
            verify_ok ? "true" : "false",
            opts->repair ? "true" : "false",
            opts->aggressive ? "true" : "false",
            (unsigned long long)stats.cat1_engine_binary_bytes,
            (unsigned long long)stats.cat4_target_artifacts_bytes,
            (unsigned long long)stats.cat5_cache_bytes,
            (unsigned long long)stats.cat5_journal_bytes,
            (unsigned long long)stats.cat5_index_and_runs_bytes,
            stats.vrc_entry_count,
            stats.journal_segment_count,
            (unsigned long long)stats.total_saved_ms,
            stats.corrupted_purged,
            stats.evicted_count,
            (unsigned long long)stats.reclaimed_bytes,
            stats.gc_wall_ms,
            (unsigned long long)(opts->has_max_cache ? opts->max_cache_mb : proj.budgets.max_cache_mb),
            (unsigned long long)(opts->has_max_journal ? opts->max_journal_mb : proj.budgets.max_journal_mb));
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("cache %s (%s): vrc=%zu (%llu B), journal_segs=%zu (%llu B), index=%llu B, corrupted=%zu, evicted=%zu, reclaimed=%llu B\n",
            opts->cache_subcmd, gate_status,
            stats.vrc_entry_count, (unsigned long long)stats.cat5_cache_bytes,
            stats.journal_segment_count, (unsigned long long)stats.cat5_journal_bytes,
            (unsigned long long)stats.cat5_index_and_runs_bytes,
            stats.corrupted_purged, stats.evicted_count, (unsigned long long)stats.reclaimed_bytes);
    }

    lci_arena_destroy(&arena);
    return rc;

usage_err:
    if (opts->json) {
        emit_error_json("cache", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci cache: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

typedef struct {
    int run_count;
    uint64_t total_bytes;
    uint64_t cache_bytes;
    uint64_t journal_bytes;
    double peak_ram_mb;
} lci_bench_ckpt_t;

static lci_exit_code_t cmd_benchmark(int argc, char **argv, int start_idx, lci_cli_opts_t *opts, const char *argv0) {
    char err[512] = {0};
    for (int i = start_idx; i < argc; i++) {
        if (is_global_flag_name(argv[i])) {
            if (!try_parse_global_flag(argc, argv, &i, opts, err, sizeof(err))) {
                goto usage_err;
            }
            continue;
        }
        if (strcmp(argv[i], "--iterations") == 0) {
            if (i + 1 >= argc || !parse_int_arg(argv[i + 1], &opts->iterations, 1, 1000000)) {
                snprintf(err, sizeof(err), "Invalid --iterations value");
                goto usage_err;
            }
            i++;
        } else if (strcmp(argv[i], "--lifecycle-runs") == 0) {
            if (i + 1 >= argc || !parse_int_arg(argv[i + 1], &opts->lifecycle_runs, 1, 1000000)) {
                snprintf(err, sizeof(err), "Invalid --lifecycle-runs value");
                goto usage_err;
            }
            i++;
        } else {
            snprintf(err, sizeof(err), "Unknown flag for benchmark: %s", argv[i]);
            goto usage_err;
        }
    }

    int iters = opts->iterations > 0 ? opts->iterations : 25;
    double t0 = lci_now_ms();

    lci_arena_t arena;
    lci_arena_init(&arena, 65536);
    lci_project_t proj;
    memset(&proj, 0, sizeof(proj));
    if (!lci_project_discover_paths(opts->repo_dir, opts->config_path, opts->shared_state_dir, &proj)) {
        snprintf(err, sizeof(err), "Failed to discover repository paths");
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    lci_host_info_t host;
    lci_query_host_info(proj.repo_root, &host);
    if (!lci_project_load_or_analyze(&arena, &proj, true, err, sizeof(err))) {
        lci_arena_destroy(&arena);
        goto usage_err;
    }

    char self_exe[512] = {0};
    get_self_exe_path(argv0, self_exe, sizeof(self_exe));
    double binary_size_kb = (double)get_file_bytes(self_exe) / 1024.0;

    /* 1. Arena + SHA-256 micro-benchmark */
    double ah0 = lci_now_ms();
    for (int k = 0; k < iters; k++) {
        lci_arena_t ta;
        lci_arena_init(&ta, 4096);
        char *buf = (char *)lci_arena_alloc(&ta, 1024);
        memset(buf, (int)('a' + (k % 26)), 1024);
        char hex[65];
        lci_sha256_bytes_hex(buf, 1024, hex);
        lci_arena_destroy(&ta);
    }
    double arena_hash_ms = (lci_now_ms() - ah0) / (double)iters;

    /* 2. Change detection micro-benchmark */
    lci_delta_t delta;
    memset(&delta, 0, sizeof(delta));
    double cd0 = lci_now_ms();
    int cd_iters = iters > 20 ? 20 : iters;
    for (int k = 0; k < cd_iters; k++) {
        if (k == cd_iters - 1) {
            /* Keep final delta in main arena without double-counting */
            lci_detect_changes(&arena, &proj, NULL, NULL, &delta);
        } else {
            lci_arena_t ta;
            lci_arena_init(&ta, 32768);
            lci_delta_t dtmp;
            memset(&dtmp, 0, sizeof(dtmp));
            lci_detect_changes(&ta, &proj, NULL, NULL, &dtmp);
            lci_arena_destroy(&ta);
        }
    }
    double change_detect_ms = (lci_now_ms() - cd0) / (double)cd_iters;

    lci_journal_t journal;
    memset(&journal, 0, sizeof(journal));
    double jl0 = lci_now_ms();
    for (int k = 0; k < iters; k++) {
        lci_arena_t ta;
        lci_arena_init(&ta, 16384);
        lci_journal_t jtmp;
        memset(&jtmp, 0, sizeof(jtmp));
        lci_journal_load(&ta, &proj, delta.head_sha, &jtmp);
        lci_arena_destroy(&ta);
    }
    double journal_load_ms = (lci_now_ms() - jl0) / (double)iters;
    lci_journal_load(&arena, &proj, delta.head_sha, &journal);

    /* 3. Plan + DAG prepare micro-benchmark */
    double pl0 = lci_now_ms();
    lci_plan_t last_plan;
    memset(&last_plan, 0, sizeof(last_plan));
    for (int k = 0; k < iters; k++) {
        lci_arena_t ta;
        lci_arena_init(&ta, 32768);
        lci_plan_t ptmp;
        memset(&ptmp, 0, sizeof(ptmp));
        ptmp.read_only_cache = true;
        lci_build_plan(&ta, &proj, &host, &delta, &journal, LCI_MODE_ADAPTIVE, LCI_STRAT_HYBRID_ADAPTIVE, true, false, &ptmp);
        int ej = 1;
        lci_dag_and_schedule_prepare(&ta, &proj, &host, &ptmp, &ej);
        lci_arena_destroy(&ta);
    }
    double plan_ms = (lci_now_ms() - pl0) / (double)iters;
    last_plan.read_only_cache = true;
    lci_build_plan(&arena, &proj, &host, &delta, &journal, LCI_MODE_ADAPTIVE, LCI_STRAT_HYBRID_ADAPTIVE, true, false, &last_plan);

    /* 4. Cache lookup micro-benchmark */
    double cl0 = lci_now_ms();
    for (int k = 0; k < iters; k++) {
        double saved = 0.0;
        lci_cache_lookup_ex(&proj, "0000000000000000000000000000000000000000000000000000000000000000", 0, false, &saved);
    }
    double cache_lookup_ms = (lci_now_ms() - cl0) / (double)iters;

    /* 5. Optional bounded lifecycle stress benchmark (--lifecycle-runs <R>) */
    lci_bench_ckpt_t ckpts[8];
    size_t ckpt_count = 0;
    double lifecycle_wall_ms = 0.0;

    if (opts->lifecycle_runs > 0) {
        double lc0 = lci_now_ms();
        char bench_root[560];
        snprintf(bench_root, sizeof(bench_root), "%s/tmp/bench_lifecycle", proj.state_local_dir);
        lci_normalize_rel_path(bench_root);
        rm_tree_recursive(bench_root);
        lci_mkdir_p(bench_root);

        lci_project_t bproj = proj;
        safe_copy_str(bproj.state_local_dir, sizeof(bproj.state_local_dir), bench_root);
        safe_copy_str(bproj.state_shared_dir, sizeof(bproj.state_shared_dir), bench_root);

        lci_task_def_t syn_task;
        memset(&syn_task, 0, sizeof(syn_task));
        syn_task.id = "bench:unit";
        syn_task.module_id = "bench";
        syn_task.category = "unit";
        syn_task.command = "true";
        syn_task.workdir = ".";
        syn_task.mandatory = true;
        syn_task.tier = 1;
        syn_task.cache_policy = LCI_CACHE_HERMETIC;
        syn_task.est_ms = 10;
        syn_task.est_ram_mb = 8;

        lci_plan_item_t syn_item;
        memset(&syn_item, 0, sizeof(syn_item));
        syn_item.task_idx = 0;
        syn_item.def = &syn_task;
        syn_item.selected = true;
        syn_item.status = LCI_STATUS_PASSED;
        syn_item.selection_reason = "benchmark_lifecycle";
        syn_item.wall_ms = 5.0;
        syn_item.cpu_ms = 4.0;
        syn_item.peak_ram_mb = 4.0;

        lci_plan_t syn_plan;
        memset(&syn_plan, 0, sizeof(syn_plan));
        syn_plan.mode = LCI_MODE_ADAPTIVE;
        syn_plan.strategy = LCI_STRAT_HYBRID_ADAPTIVE;
        syn_plan.items = &syn_item;
        syn_plan.item_count = 1;
        syn_plan.selected_count = 1;

        for (int r = 1; r <= opts->lifecycle_runs; r++) {
            lci_arena_t ia;
            lci_arena_init(&ia, 16384);

            char seed_in[64];
            snprintf(seed_in, sizeof(seed_in), "bench_key_%d", r % 256);
            lci_sha256_bytes_hex(seed_in, strlen(seed_in), syn_item.task_input_hash);
            safe_copy_str(syn_item.cache_key, sizeof(syn_item.cache_key), syn_item.task_input_hash);

            double saved = 0.0;
            if (!lci_cache_lookup_ex(&bproj, syn_item.cache_key, 0, false, &saved)) {
                lci_cache_store_ex(&bproj, syn_task.id, syn_item.cache_key, 5.0, (r % 128) != 0);
            }
            lci_listener_commit_run(&ia, &bproj, &delta, &syn_plan);

            bool is_ckpt = (r == 10 || r == 100 || r == 1000 || r == opts->lifecycle_runs);
            if ((r % 64 == 0) || is_ckpt) {
                lci_journal_t bj;
                memset(&bj, 0, sizeof(bj));
                lci_journal_load(&ia, &bproj, delta.head_sha, &bj);
            }
            if ((r % 512 == 0) || is_ckpt) {
                lci_storage_stats_t bst;
                memset(&bst, 0, sizeof(bst));
                lci_storage_run_gc(&ia, &bproj, bproj.budgets.max_cache_mb, bproj.budgets.max_journal_mb, false, &bst);
            }

            if (is_ckpt && ckpt_count < 8) {
                lci_storage_stats_t cst;
                memset(&cst, 0, sizeof(cst));
                lci_storage_collect_stats(&bproj, self_exe, &cst);
                lci_host_info_t bh;
                lci_query_host_info(bench_root, &bh);
                ckpts[ckpt_count].run_count = r;
                ckpts[ckpt_count].total_bytes = lci_dir_total_bytes(bench_root, NULL);
                ckpts[ckpt_count].cache_bytes = cst.cat5_cache_bytes;
                ckpts[ckpt_count].journal_bytes = cst.cat5_journal_bytes;
                ckpts[ckpt_count].peak_ram_mb = bh.self_peak_ram_mb;
                ckpt_count++;
            }

            lci_arena_destroy(&ia);
        }

        rm_tree_recursive(bench_root);
        lifecycle_wall_ms = lci_now_ms() - lc0;
    }

    lci_query_host_info(proj.repo_root, &host);
    last_plan.total_wall_ms = lci_now_ms() - t0;

    if (opts->json) {
        lci_buf_t b;
        lci_buf_init(&b, 8192);
        emit_report_envelope_begin(&b, "benchmark", "plan_only", LCI_EXIT_OK, "passed", &proj, &host, &delta, &journal, &last_plan, false);
        lci_buf_append_fmt(&b,
            ",\"benchmark\":{\"iterations\":%d,\"lifecycle_runs\":%d,"
            "\"arena_hash_ms\":%.4f,\"change_detect_ms\":%.4f,\"plan_ms\":%.4f,"
            "\"cache_lookup_ms\":%.4f,\"journal_load_ms\":%.4f,"
            "\"self_peak_ram_mb\":%.3f,\"binary_size_kb\":%.2f,\"lifecycle_wall_ms\":%.3f,\"lifecycle_checkpoints\":[",
            iters, opts->lifecycle_runs,
            arena_hash_ms, change_detect_ms, plan_ms,
            cache_lookup_ms, journal_load_ms,
            host.self_peak_ram_mb, binary_size_kb, lifecycle_wall_ms);
        for (size_t i = 0; i < ckpt_count; i++) {
            if (i > 0) {
                lci_buf_append_char(&b, ',');
            }
            lci_buf_append_fmt(&b,
                "{\"runs\":%d,\"total_bytes\":%llu,\"cache_bytes\":%llu,\"journal_bytes\":%llu,\"peak_ram_mb\":%.3f}",
                ckpts[i].run_count,
                (unsigned long long)ckpts[i].total_bytes,
                (unsigned long long)ckpts[i].cache_bytes,
                (unsigned long long)ckpts[i].journal_bytes,
                ckpts[i].peak_ram_mb);
        }
        lci_buf_append_str(&b, "]}");
        emit_report_envelope_end(&b);
        lci_buf_free(&b);
    } else if (!opts->quiet) {
        printf("Benchmark (iters=%d): arena_hash=%.4fms change_detect=%.3fms plan=%.3fms cache_lookup=%.4fms journal_load=%.3fms ram=%.2fMB bin=%.1fKB\n",
            iters, arena_hash_ms, change_detect_ms, plan_ms, cache_lookup_ms, journal_load_ms,
            host.self_peak_ram_mb, binary_size_kb);
        for (size_t i = 0; i < ckpt_count; i++) {
            printf("  lifecycle[%d]: total=%llu B (cache=%llu B, journal=%llu B) peak_ram=%.2f MB\n",
                ckpts[i].run_count,
                (unsigned long long)ckpts[i].total_bytes,
                (unsigned long long)ckpts[i].cache_bytes,
                (unsigned long long)ckpts[i].journal_bytes,
                ckpts[i].peak_ram_mb);
        }
    }

    lci_arena_destroy(&arena);
    return LCI_EXIT_OK;

usage_err:
    if (opts->json) {
        emit_error_json("benchmark", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci benchmark: %s\n", err);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

/* =========================================================================
 * Main Entrypoint
 * ========================================================================= */

#ifdef _WIN32
static char **build_win32_utf8_argv(int *out_argc) {
    *out_argc = 0;
    const wchar_t *cmd = GetCommandLineW();
    if (!cmd) return NULL;

    size_t cap = 16u;
    char **args = (char **)malloc(cap * sizeof(char *));
    if (!args) return NULL;
    int cnt = 0;

    const wchar_t *p = cmd;
    while (*p) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;

        size_t wcap = 256u;
        size_t wlen = 0u;
        wchar_t *tok = (wchar_t *)malloc(wcap * sizeof(wchar_t));
        if (!tok) break;

        bool in_quotes = false;
        while (*p) {
            if (!in_quotes && (*p == L' ' || *p == L'\t')) break;
            size_t bs = 0u;
            while (*p == L'\\') {
                bs++;
                p++;
            }
            if (*p == L'"') {
                size_t emit_bs = bs / 2u;
                while (wlen + emit_bs + 2u >= wcap) {
                    wcap *= 2u;
                    wchar_t *nt = (wchar_t *)realloc(tok, wcap * sizeof(wchar_t));
                    if (!nt) { free(tok); return args; }
                    tok = nt;
                }
                for (size_t k = 0; k < emit_bs; k++) tok[wlen++] = L'\\';
                if ((bs % 2u) == 0u) {
                    if (in_quotes && p[1] == L'"') {
                        tok[wlen++] = L'"';
                        p += 2;
                    } else {
                        in_quotes = !in_quotes;
                        p++;
                    }
                } else {
                    tok[wlen++] = L'"';
                    p++;
                }
            } else {
                while (wlen + bs + 2u >= wcap) {
                    wcap *= 2u;
                    wchar_t *nt = (wchar_t *)realloc(tok, wcap * sizeof(wchar_t));
                    if (!nt) { free(tok); return args; }
                    tok = nt;
                }
                for (size_t k = 0; k < bs; k++) tok[wlen++] = L'\\';
                if (*p && (in_quotes || (*p != L' ' && *p != L'\t'))) {
                    tok[wlen++] = *p++;
                }
            }
        }
        tok[wlen] = L'\0';

        int ulen = WideCharToMultiByte(CP_UTF8, 0, tok, -1, NULL, 0, NULL, NULL);
        char *uarg = (char *)malloc((ulen > 0 ? (size_t)ulen : 1u));
        if (uarg) {
            if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, tok, -1, uarg, ulen, NULL, NULL);
            else uarg[0] = '\0';
            if ((size_t)(cnt + 1) >= cap) {
                cap *= 2u;
                char **na = (char **)realloc(args, cap * sizeof(char *));
                if (!na) { free(uarg); free(tok); break; }
                args = na;
            }
            args[cnt++] = uarg;
        }
        free(tok);
    }
    args[cnt] = NULL;
    *out_argc = cnt;
    return args;
}

static void free_win32_utf8_argv(int argc, char **argv) {
    if (!argv) return;
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
}
#endif

static int lci_main_impl(int argc, char **argv) {
    lci_cli_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = LCI_MODE_ADAPTIVE;
    opts.strategy = LCI_STRAT_HYBRID_ADAPTIVE;

    char err[512] = {0};
    int idx = 1;
    while (idx < argc && argv[idx][0] == '-') {
        if (is_global_flag_name(argv[idx])) {
            if (!try_parse_global_flag(argc, argv, &idx, &opts, err, sizeof(err))) {
                if (opts.json) {
                    emit_error_json("cli", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
                } else {
                    fprintf(stderr, "lci: %s\n", err);
                }
                return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
            }
            idx++;
        } else {
            break;
        }
    }

    if (opts.version) {
        if (opts.json) {
            lci_buf_t b;
            lci_buf_init(&b, 256);
            lci_buf_append_str(&b, "{\"schema\":\"lci.version.v1\",\"version\":");
            lci_buf_append_json_str(&b, LCI_VERSION);
            lci_buf_append_str(&b, ",\"policy_version\":");
            lci_buf_append_json_str(&b, LCI_POLICY_VERSION);
            lci_buf_append_str(&b, "}\n");
            fwrite(b.data, 1, b.len, stdout);
            lci_buf_free(&b);
        } else {
            printf("lci %s (%s)\n", LCI_VERSION, LCI_POLICY_VERSION);
        }
        return LCI_EXIT_OK;
    }

    if (opts.help) {
        print_usage(stdout);
        return LCI_EXIT_OK;
    }

    if (idx >= argc) {
        if (opts.json) {
            emit_error_json("cli", "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", "Missing subcommand");
        } else {
            print_usage(stderr);
        }
        return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
    }

    const char *subcmd = argv[idx++];
    opts.subcmd = subcmd;

    /* Check if --help, --version, or --json appears after subcommand too */
    for (int j = idx; j < argc; j++) {
        if (strcmp(argv[j], "--help") == 0 || strcmp(argv[j], "-h") == 0) {
            print_usage(stdout);
            return LCI_EXIT_OK;
        }
        if (strcmp(argv[j], "--json") == 0) {
            opts.json = true;
        }
    }

    if (strcmp(subcmd, "init") == 0) {
        return cmd_init(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "inspect") == 0) {
        return cmd_inspect(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "doctor") == 0) {
        return cmd_doctor(argc, argv, idx, &opts, argv[0]);
    }
    if (strcmp(subcmd, "plan") == 0) {
        return cmd_plan(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "run") == 0) {
        return cmd_run(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "explain") == 0) {
        return cmd_explain(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "graph") == 0) {
        return cmd_graph(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "history") == 0) {
        return cmd_history(argc, argv, idx, &opts);
    }
    if (strcmp(subcmd, "cache") == 0) {
        return cmd_cache(argc, argv, idx, &opts, argv[0]);
    }
    if (strcmp(subcmd, "benchmark") == 0) {
        return cmd_benchmark(argc, argv, idx, &opts, argv[0]);
    }

    snprintf(err, sizeof(err), "Unknown subcommand: %s", subcmd);
    if (opts.json) {
        emit_error_json(subcmd, "plan_only", LCI_EXIT_USAGE_OR_CONFIG_ERROR, "error", err);
    } else {
        fprintf(stderr, "lci: %s\n", err);
        print_usage(stderr);
    }
    return LCI_EXIT_USAGE_OR_CONFIG_ERROR;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    int w_argc = 0;
    char **w_argv = build_win32_utf8_argv(&w_argc);
    if (w_argv && w_argc > 0) {
        int rc = lci_main_impl(w_argc, w_argv);
        free_win32_utf8_argv(w_argc, w_argv);
        return rc;
    }
#endif
    return lci_main_impl(argc, argv);
}
