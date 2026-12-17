#include "lci.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool lci_strieq_ascii(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool lci_path_matches_prefix(const char *file_path, const char *mod_path) {
    if (!file_path || file_path[0] == '\0') return false;
    if (!mod_path || mod_path[0] == '\0' || strcmp(mod_path, ".") == 0) {
        return true;
    }

    size_t mlen = strlen(mod_path);
    while (mlen > 0 && (mod_path[mlen - 1] == '/' || mod_path[mlen - 1] == '\\')) {
        mlen--;
    }
    if (mlen == 0) return true;

    for (size_t i = 0; i < mlen; i++) {
        char fc = file_path[i];
        char mc = mod_path[i];
        if (fc == '\0') return false;
        if (fc == '\\') fc = '/';
        if (mc == '\\') mc = '/';
        if (fc != mc) return false;
    }
    return file_path[mlen] == '\0' || file_path[mlen] == '/' || file_path[mlen] == '\\';
}

static bool lci_path_in_list(const char *file_path, const char **list, size_t count) {
    if (!file_path || file_path[0] == '\0' || !list || count == 0) return false;
    for (size_t i = 0; i < count; i++) {
        if (list[i] && strcmp(file_path, list[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool lci_is_test_change(const lci_file_change_t *ch) {
    if (!ch) return false;
    if (ch->change_class && strcmp(ch->change_class, "test") == 0) {
        return true;
    }
    if (ch->path) {
        if (strstr(ch->path, "/tests/") != NULL ||
            strstr(ch->path, "/test/") != NULL ||
            strstr(ch->path, "test_") != NULL ||
            strstr(ch->path, "_test.") != NULL ||
            strstr(ch->path, ".test.") != NULL ||
            strstr(ch->path, ".spec.") != NULL) {
            return true;
        }
    }
    return false;
}

static bool lci_is_shared_test_fixture(const char *path) {
    if (!path) return false;
    const char *base = strrchr(path, '/');
    const char *b2 = strrchr(path, '\\');
    if (b2 && (!base || b2 > base)) base = b2;
    base = base ? (base + 1) : path;
    return lci_strieq_ascii(base, "conftest.py") ||
           lci_strieq_ascii(base, "__init__.py") ||
           lci_strieq_ascii(base, "setup.py") ||
           strstr(base, "fixture") != NULL ||
           strstr(base, "helper") != NULL ||
           strstr(base, "common") != NULL ||
           strstr(base, "testutil") != NULL ||
           strstr(base, "test_main") != NULL;
}

static bool lci_cmd_has_shell_chain(const char *cmd) {
    if (!cmd) return true;
    return strstr(cmd, "&&") != NULL || strstr(cmd, "||") != NULL ||
           strchr(cmd, ';') != NULL || strchr(cmd, '|') != NULL;
}

static const char *lci_rel_to_workdir(lci_arena_t *a, const char *repo_rel, const char *workdir) {
    if (!repo_rel) return "";
    if (!workdir || !workdir[0] || strcmp(workdir, ".") == 0) return repo_rel;
    size_t wlen = strlen(workdir);
    while (wlen > 0 && (workdir[wlen - 1u] == '/' || workdir[wlen - 1u] == '\\')) wlen--;
    if (wlen > 0 && strncmp(repo_rel, workdir, wlen) == 0 &&
        (repo_rel[wlen] == '/' || repo_rel[wlen] == '\\')) {
        return lci_arena_strdup(a, repo_rel + wlen + 1u);
    }
    return repo_rel;
}

static size_t lci_scan_go_test_funcs(const char *abs_path, char out_names[][96], size_t max_names) {
    FILE *fp = lci_fopen_utf8(abs_path, "rb");
    if (!fp) return 0;
    char line[512];
    size_t cnt = 0;
    while (cnt < max_names && fgets(line, (int)sizeof(line), fp)) {
        if (strncmp(line, "func Test", 9u) == 0) {
            const char *s = line + 5;
            size_t len = 0;
            while (s[len] && (isalnum((unsigned char)s[len]) || s[len] == '_') && len + 1u < 96u) len++;
            if (len > 4u && s[len] == '(') {
                memcpy(out_names[cnt], s, len);
                out_names[cnt][len] = '\0';
                cnt++;
            }
        }
    }
    fclose(fp);
    return cnt;
}

static size_t lci_scan_rust_test_funcs(const char *abs_path, char out_names[][96], size_t max_names) {
    FILE *fp = lci_fopen_utf8(abs_path, "rb");
    if (!fp) return 0;
    char line[512];
    size_t cnt = 0;
    bool saw_test_attr = false;
    while (cnt < max_names && fgets(line, (int)sizeof(line), fp)) {
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strstr(s, "#[test]") != NULL || strstr(s, "::test]") != NULL) {
            saw_test_attr = true;
            continue;
        }
        if (saw_test_attr) {
            const char *fnp = strstr(s, "fn ");
            if (fnp) {
                fnp += 3;
                while (*fnp == ' ' || *fnp == '\t') fnp++;
                size_t len = 0;
                while (fnp[len] && (isalnum((unsigned char)fnp[len]) || fnp[len] == '_') && len + 1u < 96u) len++;
                if (len > 0) {
                    memcpy(out_names[cnt], fnp, len);
                    out_names[cnt][len] = '\0';
                    cnt++;
                }
                saw_test_attr = false;
            } else if (s[0] != '#' && s[0] != '\r' && s[0] != '\n' && s[0] != '\0') {
                saw_test_attr = false;
            }
        }
    }
    fclose(fp);
    return cnt;
}

static bool lci_try_narrow_subpackage_task(
    lci_arena_t *a,
    const lci_project_t *proj,
    const lci_delta_t *delta,
    int mod_idx,
    const bool *direct_mod,
    lci_plan_item_t *item
) {
    if (!a || !proj || !delta || !item || !item->def || mod_idx < 0 || (size_t)mod_idx >= proj->module_count) return false;
    const lci_task_def_t *def = item->def;
    if (!def->command || !def->command[0] || lci_cmd_has_shell_chain(def->command)) return false;
    if (!def->category || (strcmp(def->category, "unit") != 0 && strcmp(def->category, "integration") != 0)) return false;
    if (delta->global_invalidation || delta->env_or_toolchain_changed || delta->change_count == 0) return false;

    const lci_module_t *mod = &proj->modules[mod_idx];
    for (size_t d = 0; d < mod->dep_count; d++) {
        int um = lci_project_find_module(proj, mod->deps[d]);
        if (um >= 0 && direct_mod && direct_mod[um]) return false;
    }
    for (size_t d = 0; d < mod->inferred_dep_count; d++) {
        int um = lci_project_find_module(proj, mod->inferred_deps[d]);
        if (um >= 0 && direct_mod && direct_mod[um]) return false;
    }

    const char *test_paths[8];
    size_t test_cnt = 0;
    for (size_t c = 0; c < delta->change_count; c++) {
        const lci_file_change_t *ch = &delta->changes[c];
        if (!ch->path || !lci_path_matches_prefix(ch->path, mod->path)) continue;
        if (!lci_is_test_change(ch) || lci_is_shared_test_fixture(ch->path)) return false;
        if (ch->op_kind && strcmp(ch->op_kind, "deleted") == 0) return false;
        if (test_cnt >= 8u) return false;
        test_paths[test_cnt++] = ch->path;
    }
    if (test_cnt == 0) return false;

    const char *cmd = def->command;
    const char *wd = (def->workdir && def->workdir[0]) ? def->workdir : ".";

    if (strstr(cmd, "pytest") != NULL && strstr(cmd, " -k ") == NULL) {
        lci_buf_t ncmd, filt;
        lci_buf_init(&ncmd, 256u);
        lci_buf_init(&filt, 128u);
        lci_buf_append_str(&ncmd, cmd);
        size_t added = 0;
        for (size_t i = 0; i < test_cnt; i++) {
            const char *dot = strrchr(test_paths[i], '.');
            if (!dot || !lci_strieq_ascii(dot, ".py")) {
                lci_buf_free(&ncmd);
                lci_buf_free(&filt);
                return false;
            }
            const char *rel = lci_rel_to_workdir(a, test_paths[i], wd);
            lci_buf_append_str(&ncmd, " \"");
            lci_buf_append_str(&ncmd, rel);
            lci_buf_append_char(&ncmd, '"');
            if (added > 0) lci_buf_append_char(&filt, ',');
            lci_buf_append_str(&filt, rel);
            added++;
        }
        if (added > 0) {
            item->effective_command = lci_arena_strdup(a, ncmd.data);
            item->sub_package_filter = lci_arena_strdup(a, filt.data);
            lci_buf_free(&ncmd);
            lci_buf_free(&filt);
            return true;
        }
        lci_buf_free(&ncmd);
        lci_buf_free(&filt);
        return false;
    }

    const char *go_hit = strstr(cmd, "go test");
    bool is_go_test = (go_hit != NULL) &&
                      (go_hit == cmd || go_hit[-1] == ' ' || go_hit[-1] == '\t' || go_hit[-1] == '/' || go_hit[-1] == '\\' || go_hit[-1] == '"');
    if (is_go_test && strstr(cmd, "-run") == NULL) {
        char funcs[16][96];
        size_t fcnt = 0;
        for (size_t i = 0; i < test_cnt; i++) {
            size_t plen = strlen(test_paths[i]);
            if (plen < 8u || strcmp(test_paths[i] + plen - 8u, "_test.go") != 0) return false;
            char abs_f[1024];
            snprintf(abs_f, sizeof(abs_f), "%s/%s", proj->repo_root, test_paths[i]);
            size_t got = lci_scan_go_test_funcs(abs_f, funcs + fcnt, 16u - fcnt);
            if (got == 0) return false;
            fcnt += got;
            if (fcnt >= 16u) break;
        }
        if (fcnt > 0) {
            lci_buf_t ncmd, filt;
            lci_buf_init(&ncmd, 256u);
            lci_buf_init(&filt, 128u);
            lci_buf_append_str(&ncmd, cmd);
            lci_buf_append_str(&ncmd, " -run \"^(");
            for (size_t i = 0; i < fcnt; i++) {
                if (i > 0) { lci_buf_append_char(&ncmd, '|'); lci_buf_append_char(&filt, '|'); }
                lci_buf_append_str(&ncmd, funcs[i]);
                lci_buf_append_str(&filt, funcs[i]);
            }
            lci_buf_append_str(&ncmd, ")$\"");
            item->effective_command = lci_arena_strdup(a, ncmd.data);
            item->sub_package_filter = lci_arena_strdup(a, filt.data);
            lci_buf_free(&ncmd);
            lci_buf_free(&filt);
            return true;
        }
        return false;
    }

    if (strstr(cmd, "cargo test") != NULL && strstr(cmd, " -- ") == NULL && strstr(cmd, "--test") == NULL && test_cnt == 1u) {
        const char *tp = test_paths[0];
        size_t plen = strlen(tp);
        if (plen >= 4u && strcmp(tp + plen - 3u, ".rs") == 0) {
            const char *tdir = strstr(tp, "/tests/");
            if (tdir) {
                const char *base = tdir + 7;
                if (strchr(base, '/') == NULL) {
                    char stem[128];
                    size_t sl = strlen(base) - 3u;
                    if (sl > 0 && sl < sizeof(stem)) {
                        memcpy(stem, base, sl);
                        stem[sl] = '\0';
                        lci_buf_t ncmd;
                        lci_buf_init(&ncmd, 256u);
                        lci_buf_append_fmt(&ncmd, "%s --test %s", cmd, stem);
                        item->effective_command = lci_arena_strdup(a, ncmd.data);
                        item->sub_package_filter = lci_arena_strdup(a, stem);
                        lci_buf_free(&ncmd);
                        return true;
                    }
                }
            }
            char abs_f[1024];
            snprintf(abs_f, sizeof(abs_f), "%s/%s", proj->repo_root, tp);
            char rfuncs[8][96];
            size_t rcnt = lci_scan_rust_test_funcs(abs_f, rfuncs, 8u);
            if (rcnt == 1u) {
                lci_buf_t ncmd;
                lci_buf_init(&ncmd, 256u);
                lci_buf_append_fmt(&ncmd, "%s -- %s", cmd, rfuncs[0]);
                item->effective_command = lci_arena_strdup(a, ncmd.data);
                item->sub_package_filter = lci_arena_strdup(a, rfuncs[0]);
                lci_buf_free(&ncmd);
                return true;
            }
        }
        return false;
    }

    if (strstr(cmd, "vitest") != NULL || strstr(cmd, "jest") != NULL) {
        lci_buf_t ncmd, filt;
        lci_buf_init(&ncmd, 256u);
        lci_buf_init(&filt, 128u);
        lci_buf_append_str(&ncmd, cmd);
        for (size_t i = 0; i < test_cnt; i++) {
            const char *rel = lci_rel_to_workdir(a, test_paths[i], wd);
            lci_buf_append_str(&ncmd, " \"");
            lci_buf_append_str(&ncmd, rel);
            lci_buf_append_char(&ncmd, '"');
            if (i > 0) lci_buf_append_char(&filt, ',');
            lci_buf_append_str(&filt, rel);
        }
        item->effective_command = lci_arena_strdup(a, ncmd.data);
        item->sub_package_filter = lci_arena_strdup(a, filt.data);
        lci_buf_free(&ncmd);
        lci_buf_free(&filt);
        return true;
    }

    return false;
}

static bool lci_host_supports_task(const lci_host_info_t *host, const lci_task_def_t *def) {
    if (!host || !def) return true;
    if (def->supported_os_count > 0 && def->supported_os) {
        bool os_ok = false;
        for (size_t i = 0; i < def->supported_os_count; i++) {
            if (lci_strieq_ascii(host->os_name, def->supported_os[i])) {
                os_ok = true;
                break;
            }
        }
        if (!os_ok) return false;
    }
    if (def->supported_arch_count > 0 && def->supported_arch) {
        bool arch_ok = false;
        for (size_t i = 0; i < def->supported_arch_count; i++) {
            if (lci_strieq_ascii(host->arch_name, def->supported_arch[i])) {
                arch_ok = true;
                break;
            }
        }
        if (!arch_ok) return false;
    }
    return true;
}

typedef struct {
    size_t *items;
    size_t count;
    size_t cap;
} lci_adj_list_t;

static void lci_adj_push(lci_arena_t *a, lci_adj_list_t *list, size_t val) {
    for (size_t i = 0; i < list->count; i++) {
        if (list->items[i] == val) return;
    }
    if (list->count == list->cap) {
        size_t new_cap = (list->cap == 0) ? 4 : (list->cap * 2);
        size_t *new_items = lci_arena_alloc(a, new_cap * sizeof(size_t));
        if (!new_items) return;
        if (list->count > 0 && list->items) {
            memcpy(new_items, list->items, list->count * sizeof(size_t));
        }
        list->items = new_items;
        list->cap = new_cap;
    }
    list->items[list->count++] = val;
}

static void lci_compute_key_dfs(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    lci_plan_t *plan,
    size_t task_idx,
    uint8_t *visit_state
) {
    if (visit_state[task_idx] != 0) return;
    visit_state[task_idx] = 1; /* visiting */

    const lci_task_def_t *def = &proj->tasks[task_idx];
    lci_plan_item_t *item = &plan->items[task_idx];

    lci_buf_t joined;
    lci_buf_init(&joined, 128);

    for (size_t d = 0; d < def->dep_count; d++) {
        int dep_idx = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
        if (dep_idx < 0) continue;
        size_t uidx = (size_t)dep_idx;
        if (visit_state[uidx] == 0) {
            lci_compute_key_dfs(a, proj, host, plan, uidx, visit_state);
        }
        if (joined.len > 0) {
            lci_buf_append_char(&joined, '|');
        }
        if (plan->items[uidx].cache_key[0] != '\0') {
            lci_buf_append_str(&joined, plan->items[uidx].cache_key);
        } else {
            lci_buf_append_str(&joined, "none");
        }
    }

    const char *dep_arg = (joined.len > 0 && joined.data) ? joined.data : "none";
    lci_cache_compute_key(
        a,
        proj,
        host,
        task_idx,
        dep_arg,
        item->task_input_hash,
        item->cache_key
    );
    lci_buf_free(&joined);

    visit_state[task_idx] = 2; /* done */
}

static const char *lci_build_dep_chain_desc(
    lci_arena_t *a,
    const lci_project_t *proj,
    const lci_task_def_t *def,
    int mod_idx
) {
    lci_buf_t buf;
    lci_buf_init(&buf, 128);
    if (mod_idx >= 0 && (size_t)mod_idx < proj->module_count) {
        const lci_module_t *mod = &proj->modules[mod_idx];
        lci_buf_append_fmt(
            &buf,
            "module:%s (conf=%s, deps=%zu",
            mod->id ? mod->id : "unknown",
            lci_confidence_str(mod->dep_confidence),
            mod->dep_count
        );
        if (mod->dep_count > 0 && mod->deps) {
            lci_buf_append_str(&buf, ": ");
            size_t shown = mod->dep_count < 4 ? mod->dep_count : 4;
            for (size_t i = 0; i < shown; i++) {
                if (i > 0) lci_buf_append_str(&buf, ",");
                lci_buf_append_str(&buf, mod->deps[i] ? mod->deps[i] : "?");
            }
            if (mod->dep_count > shown) {
                lci_buf_append_str(&buf, ",...");
            }
        }
        lci_buf_append_char(&buf, ')');
    } else {
        lci_buf_append_fmt(&buf, "task:%s (no_module, task_deps=%zu)", def->id ? def->id : "?", def->dep_count);
    }
    char *out = lci_arena_strdup(a, buf.data ? buf.data : "");
    lci_buf_free(&buf);
    return out;
}

bool lci_build_plan(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    const lci_delta_t *delta,
    const lci_journal_t *journal,
    lci_mode_t mode,
    lci_strategy_t strat,
    bool use_cache,
    bool allow_unsound_pts,
    lci_plan_t *plan
) {
    if (!a || !proj || !host || !delta || !plan) return false;

    double t0 = lci_now_ms();

    /* Preserve caller-configured execution knobs on `plan` while resetting outputs */
    plan->mode = mode;
    plan->strategy = strat;
    plan->strategy_used_label = lci_strategy_str(strat);
    plan->optimality_class = "exact_minimal_sound_closure";
    plan->allow_unsound_pts = allow_unsound_pts;
    plan->use_cache = (mode == LCI_MODE_FULL || mode == LCI_MODE_AUDIT) ? false : use_cache;
    plan->has_cycle = false;
    plan->unknown_escalation = false;
    plan->disk_breaker_tripped = false;
    plan->toctou_drift_detected = false;
    plan->critical_path_ms = 0;
    plan->first_failure_ms = 0.0;
    plan->has_first_failure = false;
    plan->selected_count = 0;
    plan->omitted_count = 0;
    plan->impact_and_select_ms = 0.0;
    plan->dag_plan_ms = 0.0;
    plan->execution_wall_ms = 0.0;
    plan->journal_commit_ms = 0.0;
    plan->total_wall_ms = 0.0;

    size_t mod_cnt = proj->module_count;
    size_t task_cnt = proj->task_count;
    size_t mod_alloc = mod_cnt > 0 ? mod_cnt : 1;
    size_t task_alloc = task_cnt > 0 ? task_cnt : 1;

    plan->affected_modules_known = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    plan->affected_modules_estimated = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    plan->active_modules = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    plan->items = lci_arena_alloc(a, task_alloc * sizeof(lci_plan_item_t));
    plan->item_count = task_cnt;
    plan->topo_order = lci_arena_alloc(a, task_alloc * sizeof(size_t));

    if (!plan->affected_modules_known || !plan->affected_modules_estimated ||
        !plan->active_modules || !plan->items || !plan->topo_order) {
        return false;
    }

    memset(plan->affected_modules_known, 0, mod_alloc * sizeof(bool));
    memset(plan->affected_modules_estimated, 0, mod_alloc * sizeof(bool));
    memset(plan->active_modules, 0, mod_alloc * sizeof(bool));
    memset(plan->items, 0, task_alloc * sizeof(lci_plan_item_t));
    memset(plan->topo_order, 0, task_alloc * sizeof(size_t));

    for (size_t i = 0; i < task_cnt; i++) {
        plan->items[i].task_idx = i;
        plan->items[i].def = &proj->tasks[i];
        plan->items[i].status = LCI_STATUS_SKIPPED;
        plan->items[i].impact_confidence = LCI_CONF_KNOWN;
    }

    bool *direct_mod = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    bool *mod_has_changed_test = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    bool *widened_unknown = lci_arena_alloc(a, mod_alloc * sizeof(bool));
    int *task_mod_idx = lci_arena_alloc(a, task_alloc * sizeof(int));
    if (!direct_mod || !mod_has_changed_test || !widened_unknown || !task_mod_idx) {
        return false;
    }
    memset(direct_mod, 0, mod_alloc * sizeof(bool));
    memset(mod_has_changed_test, 0, mod_alloc * sizeof(bool));
    memset(widened_unknown, 0, mod_alloc * sizeof(bool));

    for (size_t i = 0; i < task_cnt; i++) {
        task_mod_idx[i] = (proj->tasks[i].resolved_mod_idx >= 0 && (size_t)proj->tasks[i].resolved_mod_idx < mod_cnt)
            ? proj->tasks[i].resolved_mod_idx
            : lci_project_find_module(proj, proj->tasks[i].module_id);
    }

    /* Map delta->changes to direct modules and detect unowned test/code/config changes */
    bool any_unowned_test_change = false;
    bool any_unowned_code_or_cfg_change = false;
    for (size_t c = 0; c < delta->change_count; c++) {
        const lci_file_change_t *ch = &delta->changes[c];
        bool is_test = lci_is_test_change(ch);
        bool matched_any_mod = false;
        for (size_t m = 0; m < mod_cnt; m++) {
            const lci_module_t *mod = &proj->modules[m];
            bool hit = lci_path_matches_prefix(ch->path, mod->path) ||
                       lci_path_matches_prefix(ch->old_path, mod->path);

            if (!hit && strat != LCI_STRAT_PATH_FILTER) {
                hit = lci_path_in_list(ch->path, mod->lockfiles, mod->lockfile_count) ||
                      lci_path_in_list(ch->old_path, mod->lockfiles, mod->lockfile_count) ||
                      lci_path_in_list(ch->path, mod->build_files, mod->build_file_count) ||
                      lci_path_in_list(ch->old_path, mod->build_files, mod->build_file_count);
            }

            if (hit) {
                matched_any_mod = true;
                direct_mod[m] = true;
                plan->affected_modules_known[m] = true;
                if (is_test) {
                    mod_has_changed_test[m] = true;
                }
            }
        }
        if (!matched_any_mod && strat != LCI_STRAT_PATH_FILTER) {
            if (is_test) {
                any_unowned_test_change = true;
            } else if (ch->change_class &&
                       (strcmp(ch->change_class, "build_config") == 0 ||
                        strcmp(ch->change_class, "test_config") == 0 ||
                        strcmp(ch->change_class, "dependency_lock") == 0 ||
                        strcmp(ch->change_class, "ci_config") == 0 ||
                        strcmp(ch->change_class, "toolchain") == 0)) {
                any_unowned_code_or_cfg_change = true;
            } else if (ch->path) {
                const char *dot = strrchr(ch->path, '.');
                bool pure_doc = (dot && (lci_strieq_ascii(dot, ".md") ||
                                         lci_strieq_ascii(dot, ".rst") ||
                                         lci_strieq_ascii(dot, ".txt")));
                if (!pure_doc) {
                    any_unowned_code_or_cfg_change = true;
                }
            }
        }
    }

    /* Fixed priority weights for Smith-ratio ordering */
    const int64_t tw_fail = 1000, tw_new = 500, tw_direct = 300, tw_short_ms = 500;
    const int64_t tw_consec_fail = 800, tw_est_floor = 10;

    /* Self-Lightweight Short-Circuit (Section 11.4 — single-module mini projects only) */
    bool small_fastpath = false;
    if (strat == LCI_STRAT_HYBRID_ADAPTIVE && mode == LCI_MODE_ADAPTIVE) {
        uint64_t sum_est_ms = 0;
        for (size_t i = 0; i < task_cnt; i++) {
            sum_est_ms += proj->tasks[i].est_ms;
        }
        if (delta->change_count > 0 &&
            mod_cnt <= 1 &&
            delta->total_files_indexed <= 32 &&
            task_cnt <= 4 &&
            sum_est_ms <= (uint64_t)tw_short_ms) {
            small_fastpath = true;
            plan->strategy_used_label = "small_suite_full_fastpath";
            for (size_t m = 0; m < mod_cnt; m++) {
                plan->affected_modules_known[m] = true;
            }
            for (size_t i = 0; i < task_cnt; i++) {
                plan->items[i].selected = true;
                plan->items[i].selection_reason = "small_suite_full_fastpath";
            }
        }
    }

    if (!small_fastpath && mode == LCI_MODE_FULL) {
        for (size_t m = 0; m < mod_cnt; m++) {
            plan->affected_modules_known[m] = true;
        }
        for (size_t i = 0; i < task_cnt; i++) {
            plan->items[i].selected = true;
            plan->items[i].selection_reason = "full_mode_all_tasks";
        }
    } else if (!small_fastpath) {
        /* Build reverse-dependency graphs across proj->modules */
        lci_adj_list_t *known_rdeps = lci_arena_alloc(a, mod_alloc * sizeof(lci_adj_list_t));
        lci_adj_list_t *est_rdeps = lci_arena_alloc(a, mod_alloc * sizeof(lci_adj_list_t));
        size_t *bfs_q = lci_arena_alloc(a, mod_alloc * sizeof(size_t));
        if (!known_rdeps || !est_rdeps || !bfs_q) return false;
        memset(known_rdeps, 0, mod_alloc * sizeof(lci_adj_list_t));
        memset(est_rdeps, 0, mod_alloc * sizeof(lci_adj_list_t));

        for (size_t v = 0; v < mod_cnt; v++) {
            const lci_module_t *mod = &proj->modules[v];
            for (size_t d = 0; d < mod->dep_count; d++) {
                int u = lci_project_find_module(proj, mod->deps[d]);
                if (u >= 0) {
                    lci_adj_push(a, &known_rdeps[u], v);
                }
            }
            for (size_t d = 0; d < mod->inferred_dep_count; d++) {
                int u = lci_project_find_module(proj, mod->inferred_deps[d]);
                if (u >= 0) {
                    lci_adj_push(a, &est_rdeps[u], v);
                }
            }
        }

        if (strat == LCI_STRAT_FIXED_RULES) {
            for (size_t i = 0; i < task_cnt; i++) {
                if (proj->tasks[i].mandatory || proj->tasks[i].tier <= 1) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = "fixed_rule_mandatory";
                }
            }
        } else if (strat == LCI_STRAT_PATH_FILTER) {
            /* B2: Static path filter ONLY (direct module prefix match, no rdeps, no global/lockfile escalation) */
            for (size_t i = 0; i < task_cnt; i++) {
                int m = task_mod_idx[i];
                if (m >= 0 && direct_mod[m]) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = "direct_module_change";
                }
            }
        } else if (strat == LCI_STRAT_DEPENDENCY_CLOSURE) {
            /* B3: Reverse BFS over known deps + global_invalidation, WITHOUT unknown-reflection widening */
            if (delta->global_invalidation) {
                for (size_t m = 0; m < mod_cnt; m++) {
                    plan->affected_modules_known[m] = true;
                }
            } else {
                size_t qh = 0, qt = 0;
                for (size_t m = 0; m < mod_cnt; m++) {
                    if (plan->affected_modules_known[m]) {
                        bfs_q[qt++] = m;
                    }
                }
                while (qh < qt) {
                    size_t u = bfs_q[qh++];
                    for (size_t k = 0; k < known_rdeps[u].count; k++) {
                        size_t v = known_rdeps[u].items[k];
                        if (!plan->affected_modules_known[v]) {
                            plan->affected_modules_known[v] = true;
                            bfs_q[qt++] = v;
                        }
                    }
                }
            }

            for (size_t i = 0; i < task_cnt; i++) {
                int m = task_mod_idx[i];
                if (delta->global_invalidation) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = "global_invalidation";
                } else if (m >= 0 && plan->affected_modules_known[m]) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = direct_mod[m] ? "direct_module_change" : "transitive_rdep_closure";
                }
            }
        } else {
            /* safe_rts, safe_rts_history, probabilistic_priority, predictive_pts_optin, resource_adaptive, hybrid_adaptive */
            bool global_escalate = delta->global_invalidation || delta->env_or_toolchain_changed || any_unowned_code_or_cfg_change;
            if (any_unowned_code_or_cfg_change || any_unowned_test_change) {
                plan->unknown_escalation = true;
            }
            if (global_escalate) {
                for (size_t m = 0; m < mod_cnt; m++) {
                    plan->affected_modules_known[m] = true;
                }
            } else {
                /* 1. Known reverse-BFS closure */
                size_t qh = 0, qt = 0;
                for (size_t m = 0; m < mod_cnt; m++) {
                    if (plan->affected_modules_known[m]) {
                        bfs_q[qt++] = m;
                    }
                }
                while (qh < qt) {
                    size_t u = bfs_q[qh++];
                    for (size_t k = 0; k < known_rdeps[u].count; k++) {
                        size_t v = known_rdeps[u].items[k];
                        if (!plan->affected_modules_known[v]) {
                            plan->affected_modules_known[v] = true;
                            bfs_q[qt++] = v;
                        }
                    }
                }

                /* 2. Estimated reverse-BFS closure over known + inferred edges */
                qh = 0;
                qt = 0;
                for (size_t m = 0; m < mod_cnt; m++) {
                    if (plan->affected_modules_known[m]) {
                        bfs_q[qt++] = m;
                    }
                }
                while (qh < qt) {
                    size_t u = bfs_q[qh++];
                    for (size_t k = 0; k < known_rdeps[u].count; k++) {
                        size_t v = known_rdeps[u].items[k];
                        if (!plan->affected_modules_known[v] && !plan->affected_modules_estimated[v]) {
                            plan->affected_modules_estimated[v] = true;
                            bfs_q[qt++] = v;
                        }
                    }
                    for (size_t k = 0; k < est_rdeps[u].count; k++) {
                        size_t v = est_rdeps[u].items[k];
                        if (!plan->affected_modules_known[v] && !plan->affected_modules_estimated[v]) {
                            plan->affected_modules_estimated[v] = true;
                            bfs_q[qt++] = v;
                        }
                    }
                }

                /* 3. Conservative C_unknown Escalation (3-Way Sound Safe RTS Separation):
                 * (a)  If a module with unknown/dynamic deps itself changed -> escalate ALL modules.
                 * (b1) If an unknown/dynamic module was statically reached via known/estimated rdeps ->
                 *      widen its Weakly Connected Component WCC(m) to capture subsystem reflection callbacks.
                 * (b2) If an unknown/dynamic module was NOT statically reached, under non-empty delta ->
                 *      select ONLY the unknown module and its directed reverse closure rdeps*(m)
                 *      (known_rdeps U est_rdeps), NEVER traversing forward mu->deps into unaffected base modules. */
                bool direct_unknown_mod_changed = false;
                for (size_t m = 0; m < mod_cnt; m++) {
                    if (direct_mod[m] && (proj->modules[m].has_unknown_dynamic_deps ||
                                          proj->modules[m].dep_confidence == LCI_CONF_UNKNOWN)) {
                        direct_unknown_mod_changed = true;
                        break;
                    }
                }

                bool *wcc_visited = lci_arena_alloc(a, mod_alloc * sizeof(bool));
                bool *unk_rdep_visited = lci_arena_alloc(a, mod_alloc * sizeof(bool));
                if (!wcc_visited || !unk_rdep_visited) return false;
                memset(wcc_visited, 0, mod_alloc * sizeof(bool));
                memset(unk_rdep_visited, 0, mod_alloc * sizeof(bool));

                if (direct_unknown_mod_changed) {
                    plan->unknown_escalation = true;
                    for (size_t m = 0; m < mod_cnt; m++) {
                        if (!plan->affected_modules_known[m]) {
                            plan->affected_modules_estimated[m] = true;
                        }
                        widened_unknown[m] = true;
                    }
                } else {
                    bool any_repo_delta = (delta->change_count > 0);
                    /* Pass (b1): WCC widening ONLY for statically reached unknown modules */
                    qh = 0;
                    qt = 0;
                    for (size_t m = 0; m < mod_cnt; m++) {
                        bool is_unk = (proj->modules[m].has_unknown_dynamic_deps ||
                                       proj->modules[m].dep_confidence == LCI_CONF_UNKNOWN);
                        bool reached = plan->affected_modules_known[m] || plan->affected_modules_estimated[m];
                        if (is_unk && reached) {
                            plan->unknown_escalation = true;
                            if (!plan->affected_modules_known[m]) {
                                plan->affected_modules_estimated[m] = true;
                            }
                            widened_unknown[m] = true;
                            if (!wcc_visited[m]) {
                                wcc_visited[m] = true;
                                bfs_q[qt++] = m;
                            }
                        }
                    }

                    while (qh < qt) {
                        size_t u = bfs_q[qh++];
                        /* Protect the entire component from predictive pruning,
                           including tasks already reached by the initial BFS. */
                        widened_unknown[u] = true;
                        if (!plan->affected_modules_known[u] && !plan->affected_modules_estimated[u]) {
                            plan->affected_modules_estimated[u] = true;
                        }

                        const lci_module_t *mu = &proj->modules[u];
                        for (size_t d = 0; d < mu->dep_count; d++) {
                            int nbr = lci_project_find_module(proj, mu->deps[d]);
                            if (nbr >= 0 && !wcc_visited[nbr]) {
                                wcc_visited[nbr] = true;
                                bfs_q[qt++] = (size_t)nbr;
                            }
                        }
                        for (size_t d = 0; d < mu->inferred_dep_count; d++) {
                            int nbr = lci_project_find_module(proj, mu->inferred_deps[d]);
                            if (nbr >= 0 && !wcc_visited[nbr]) {
                                wcc_visited[nbr] = true;
                                bfs_q[qt++] = (size_t)nbr;
                            }
                        }
                        for (size_t k = 0; k < known_rdeps[u].count; k++) {
                            size_t nbr = known_rdeps[u].items[k];
                            if (!wcc_visited[nbr]) {
                                wcc_visited[nbr] = true;
                                bfs_q[qt++] = nbr;
                            }
                        }
                        for (size_t k = 0; k < est_rdeps[u].count; k++) {
                            size_t nbr = est_rdeps[u].items[k];
                            if (!wcc_visited[nbr]) {
                                wcc_visited[nbr] = true;
                                bfs_q[qt++] = nbr;
                            }
                        }
                    }

                    /* Pass (b2): Unreached unknown modules under non-empty delta -> directed rdeps*(m) ONLY */
                    if (any_repo_delta) {
                        qh = 0;
                        qt = 0;
                        for (size_t m = 0; m < mod_cnt; m++) {
                            bool is_unk = (proj->modules[m].has_unknown_dynamic_deps ||
                                           proj->modules[m].dep_confidence == LCI_CONF_UNKNOWN);
                            if (is_unk && !wcc_visited[m] && !unk_rdep_visited[m]) {
                                plan->unknown_escalation = true;
                                if (!plan->affected_modules_known[m]) {
                                    plan->affected_modules_estimated[m] = true;
                                }
                                widened_unknown[m] = true;
                                unk_rdep_visited[m] = true;
                                bfs_q[qt++] = m;
                            }
                        }
                        while (qh < qt) {
                            size_t u = bfs_q[qh++];
                            for (size_t k = 0; k < known_rdeps[u].count; k++) {
                                size_t v = known_rdeps[u].items[k];
                                if (!unk_rdep_visited[v]) {
                                    unk_rdep_visited[v] = true;
                                    if (!plan->affected_modules_known[v]) {
                                        plan->affected_modules_estimated[v] = true;
                                    }
                                    widened_unknown[v] = true;
                                    bfs_q[qt++] = v;
                                }
                            }
                            for (size_t k = 0; k < est_rdeps[u].count; k++) {
                                size_t v = est_rdeps[u].items[k];
                                if (!unk_rdep_visited[v]) {
                                    unk_rdep_visited[v] = true;
                                    if (!plan->affected_modules_known[v]) {
                                        plan->affected_modules_estimated[v] = true;
                                    }
                                    widened_unknown[v] = true;
                                    bfs_q[qt++] = v;
                                }
                            }
                        }
                    }
                }
            }

            for (size_t i = 0; i < task_cnt; i++) {
                int m = task_mod_idx[i];
                const lci_task_def_t *td = &proj->tasks[i];
                const lci_task_hist_t *h0 = journal ? lci_journal_find(journal, td->id) : NULL;
                if (global_escalate) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = delta->global_invalidation
                        ? "global_invalidation"
                        : (delta->env_or_toolchain_changed
                            ? "env_or_toolchain_changed"
                            : "unowned_path_conservative_escalation");
                    if (any_unowned_code_or_cfg_change && !delta->global_invalidation && !delta->env_or_toolchain_changed) {
                        plan->items[i].impact_confidence = LCI_CONF_UNKNOWN;
                    }
                } else if (any_unowned_test_change && td->category &&
                           (strcmp(td->category, "unit") == 0 ||
                            strcmp(td->category, "integration") == 0 ||
                            strcmp(td->category, "contract") == 0 ||
                            strcmp(td->category, "e2e") == 0 ||
                            strcmp(td->category, "differential") == 0)) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = "unowned_test_file_change";
                    plan->items[i].impact_confidence = LCI_CONF_UNKNOWN;
                } else if (td->mandatory && mode != LCI_MODE_PLAN_ONLY &&
                           ((delta->change_count == 0 && (h0 == NULL || h0->ring_64 == 0ULL)) ||
                            (h0 != NULL && h0->consecutive_failures > 0))) {
                    plan->items[i].selected = true;
                    plan->items[i].selection_reason = (h0 != NULL && h0->consecutive_failures > 0)
                        ? "unresolved_mandatory_failure"
                        : "cold_history_mandatory_bootstrap";
                    plan->items[i].impact_confidence = (h0 != NULL && h0->consecutive_failures > 0)
                        ? LCI_CONF_KNOWN
                        : LCI_CONF_UNKNOWN;
                } else if (m >= 0 && (plan->affected_modules_known[m] || plan->affected_modules_estimated[m])) {
                    plan->items[i].selected = true;
                    if (direct_mod[m]) {
                        plan->items[i].selection_reason = "direct_module_change";
                        plan->items[i].impact_confidence = LCI_CONF_KNOWN;
                    } else if (widened_unknown[m]) {
                        plan->items[i].selection_reason = "unknown_dependency_escalation";
                        plan->items[i].impact_confidence = LCI_CONF_UNKNOWN;
                    } else if (plan->affected_modules_known[m]) {
                        plan->items[i].selection_reason = "transitive_rdep_closure";
                        plan->items[i].impact_confidence = LCI_CONF_KNOWN;
                    } else {
                        plan->items[i].selection_reason = "estimated_rdep_closure";
                        plan->items[i].impact_confidence = LCI_CONF_ESTIMATED;
                    }
                }
            }
        }
    }

    /* Fast mode tier deferral: defer tier >= 2 tasks (unless needed by C_dep upward closure below) */
    if (mode == LCI_MODE_FAST) {
        for (size_t i = 0; i < task_cnt; i++) {
            if (plan->items[i].selected && proj->tasks[i].tier >= 2) {
                plan->items[i].selected = false;
                plan->items[i].status = LCI_STATUS_SKIPPED;
                plan->items[i].omission_reason = "fast_mode_tier_deferral";
                plan->items[i].non_guaranteed_scope = "Deferred Tier >= 2 integration/e2e gate in --fast mode (fast_partial_only)";
            }
        }
    }

    /* Task Precedence Upward Closure (C_dep): if v is selected and depends on u, ensure u is selected */
    bool changed_dep_closure = true;
    while (changed_dep_closure) {
        changed_dep_closure = false;
        for (size_t i = 0; i < task_cnt; i++) {
            if (!plan->items[i].selected) continue;
            const lci_task_def_t *def = &proj->tasks[i];
            for (size_t d = 0; d < def->dep_count; d++) {
                int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                if (u >= 0 && !plan->items[u].selected) {
                    plan->items[u].selected = true;
                    plan->items[u].selection_reason = "task_dependency_closure";
                    plan->items[u].omission_reason = NULL;
                    changed_dep_closure = true;
                }
            }
        }
    }

    /* Host OS / Arch Capability Check */
    for (size_t i = 0; i < task_cnt; i++) {
        if (!lci_host_supports_task(host, &proj->tasks[i])) {
            plan->items[i].selected = false;
            plan->items[i].status = LCI_STATUS_UNSUPPORTED;
            plan->items[i].omission_reason = "host_platform_unsupported";
            plan->items[i].non_guaranteed_scope = "Cross-OS/arch verification on unsupported host platform";
        }
    }

    /* Fail-Closed Propagation: tasks depending on unsupported or blocked prerequisites MUST NOT run */
    bool prop_blocked = true;
    while (prop_blocked) {
        prop_blocked = false;
        for (size_t i = 0; i < task_cnt; i++) {
            if (!plan->items[i].selected || plan->items[i].status == LCI_STATUS_BLOCKED) continue;
            const lci_task_def_t *def = &proj->tasks[i];
            for (size_t d = 0; d < def->dep_count; d++) {
                int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                if (u < 0 || plan->items[u].status == LCI_STATUS_UNSUPPORTED ||
                    plan->items[u].status == LCI_STATUS_BLOCKED) {
                    plan->items[i].status = LCI_STATUS_BLOCKED;
                    plan->items[i].failure_reason = (u < 0)
                        ? "missing_dependency_definition"
                        : (plan->items[u].status == LCI_STATUS_UNSUPPORTED
                            ? "upstream_dependency_unsupported"
                            : "upstream_dependency_blocked");
                    prop_blocked = true;
                    break;
                }
            }
        }
    }

    /* Compute cache keys in dependency order for selected tasks when cache or journal tracking is active */
    uint8_t *visit_state = lci_arena_alloc(a, task_alloc * sizeof(uint8_t));
    if (!visit_state) return false;
    memset(visit_state, 0, task_alloc * sizeof(uint8_t));

    if (!plan->skip_key_hash &&
        (plan->use_cache || mode == LCI_MODE_FULL || delta->change_count > 0 ||
         (journal != NULL && journal->count > 0))) {
        /* Pre-batch parallel module tree SHA-256 computation across all modules needed by selected tasks
           AND their forward transitive module dependency closure */
        if (mod_cnt > 0) {
            bool *need_mod_hash = lci_arena_alloc(a, mod_alloc * sizeof(bool));
            if (need_mod_hash) {
                memset(need_mod_hash, 0, mod_alloc * sizeof(bool));
                for (size_t i = 0; i < task_cnt; i++) {
                    if (!plan->items[i].selected) continue;
                    int midx = task_mod_idx[i];
                    if (midx >= 0 && (size_t)midx < mod_cnt) {
                        need_mod_hash[midx] = true;
                    }
                }
                bool expanded = true;
                while (expanded) {
                    expanded = false;
                    for (size_t m = 0; m < mod_cnt; m++) {
                        if (!need_mod_hash[m]) continue;
                        const lci_module_t *mod = &proj->modules[m];
                        for (size_t d = 0; d < mod->dep_count; d++) {
                            int dm = lci_project_find_module(proj, mod->deps[d]);
                            if (dm >= 0 && (size_t)dm < mod_cnt && !need_mod_hash[(size_t)dm]) {
                                need_mod_hash[(size_t)dm] = true;
                                expanded = true;
                            }
                        }
                        for (size_t d = 0; d < mod->inferred_dep_count; d++) {
                            int dm = lci_project_find_module(proj, mod->inferred_deps[d]);
                            if (dm >= 0 && (size_t)dm < mod_cnt && !need_mod_hash[(size_t)dm]) {
                                need_mod_hash[(size_t)dm] = true;
                                expanded = true;
                            }
                        }
                    }
                }
                lci_project_compute_module_hashes_parallel(host, proj, need_mod_hash);
            }
        }
        for (size_t i = 0; i < task_cnt; i++) {
            if (plan->items[i].selected && visit_state[i] == 0) {
                lci_compute_key_dfs(a, proj, host, plan, i, visit_state);
            }
        }
    }

    /* Journal lookup, flaky flag, new/modified test bypass, PTS opt-in pruning, Smith priority, and parallel VRC lookup */
    size_t *vrc_cands = lci_arena_alloc(a, task_alloc * sizeof(size_t));
    size_t vrc_cand_cnt = 0;

    /* Mark tasks required as upstream prerequisites by other selected tasks so PTS opt-in cannot orphan dependents */
    bool *required_by_dep = lci_arena_alloc(a, task_alloc * sizeof(bool));
    if (required_by_dep) {
        memset(required_by_dep, 0, task_alloc * sizeof(bool));
        for (size_t i = 0; i < task_cnt; i++) {
            if (!plan->items[i].selected) continue;
            const lci_task_def_t *def = &proj->tasks[i];
            for (size_t d = 0; d < def->dep_count; d++) {
                int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                if (u >= 0 && (size_t)u < task_cnt) {
                    required_by_dep[(size_t)u] = true;
                }
            }
        }
    }

    for (size_t i = 0; i < task_cnt; i++) {
        lci_plan_item_t *item = &plan->items[i];
        const lci_task_def_t *def = &proj->tasks[i];
        int m = task_mod_idx[i];

        const lci_task_hist_t *hist = journal ? lci_journal_find(journal, def->id) : NULL;
        bool directly_changed_test_file = (m >= 0 && mod_has_changed_test[m]);
        item->directly_changed = (m >= 0 && direct_mod[m]);
        item->flaky_candidate = (hist != NULL && hist->flaky_candidate);

        if (item->selected) {
            item->new_or_modified_test = (hist == NULL) ||
                (!plan->skip_key_hash && strcmp(hist->last_input_hash, item->task_input_hash) != 0) ||
                directly_changed_test_file;

            /* Smith-Ratio Priority Score (incorporating empirical Journal ewma_wall_ms when available) */
            uint32_t runs = (hist != NULL && hist->runs > 0) ? hist->runs : 1;
            uint32_t failures = (hist != NULL) ? hist->failures : 0;
            uint32_t raw_est = (hist != NULL && hist->runs > 0 && hist->ewma_wall_ms >= 1.0 && hist->ewma_wall_ms <= 86400000.0)
                ? (uint32_t)(hist->ewma_wall_ms + 0.5)
                : def->est_ms;
            uint32_t est_ms = (raw_est >= (uint32_t)tw_est_floor) ? raw_est : (uint32_t)tw_est_floor;
            int64_t fail_density = ((int64_t)failures * 1000 + 50) / (int64_t)runs;
            int64_t score = (fail_density * tw_fail) / (int64_t)est_ms;
            if (item->new_or_modified_test) score += tw_new;
            if (item->directly_changed) score += tw_direct;
            if (item->flaky_candidate) score += 200;
            if (hist != NULL && hist->consecutive_failures > 0) score += tw_consec_fail;
            item->priority_score = score;

            /* Predictive PTS Opt-In (unsound pruning ONLY if explicitly enabled and opted in;
             * NEVER overrides C_unknown / unknown-confidence module conservative escalation or required prerequisites) */
            bool is_unknown_task = (item->impact_confidence == LCI_CONF_UNKNOWN) ||
                (m >= 0 && (widened_unknown[m] ||
                            proj->modules[m].has_unknown_dynamic_deps ||
                            proj->modules[m].dep_confidence == LCI_CONF_UNKNOWN));
            if (strat == LCI_STRAT_PREDICTIVE_PTS_OPTIN && allow_unsound_pts &&
                mode != LCI_MODE_FULL && mode != LCI_MODE_AUDIT &&
                !(required_by_dep && required_by_dep[i]) &&
                !is_unknown_task &&
                !item->directly_changed && !item->new_or_modified_test &&
                def->tier >= 2 && (hist != NULL && hist->failures == 0)) {
                item->selected = false;
                item->status = LCI_STATUS_SKIPPED;
                item->omission_reason = "probabilistic_pts_pruned";
                item->non_guaranteed_scope = "probabilistic_subset: non-direct Tier-2 task with 0 historical failures omitted";
                continue;
            }

            /* Opt-In Sub-Package Test-Case Narrowing (sound pure-test-file edits only; never caches partial receipts) */
            if (plan->sub_package_tests &&
                mode != LCI_MODE_FULL && mode != LCI_MODE_AUDIT &&
                item->status != LCI_STATUS_BLOCKED &&
                lci_try_narrow_subpackage_task(a, proj, delta, m, direct_mod, item)) {
                item->non_guaranteed_scope = "Sub-package narrowing ran only changed test targets; unchanged tests in the same module were deferred";
            }

            /* Queue VRC Cache Check candidate only when full input identity is bounded and last run did not fail */
            bool unknown_unbounded_delta = (delta->change_count > 0) &&
                (any_unowned_test_change || any_unowned_code_or_cfg_change || is_unknown_task);
            if (!plan->skip_key_hash &&
                !item->sub_package_filter &&
                vrc_cands != NULL &&
                item->status != LCI_STATUS_BLOCKED &&
                !unknown_unbounded_delta &&
                !(hist != NULL && hist->consecutive_failures > 0) &&
                plan->use_cache &&
                mode != LCI_MODE_FULL &&
                mode != LCI_MODE_AUDIT &&
                def->cache_policy != LCI_CACHE_NEVER &&
                !(def->cache_policy == LCI_CACHE_CONDITIONAL_TTL && def->ttl_seconds == 0) &&
                !item->flaky_candidate) {
                vrc_cands[vrc_cand_cnt++] = i;
            }
        }
    }

    if (vrc_cand_cnt > 0) {
        bool allow_vrc_touch = (mode != LCI_MODE_PLAN_ONLY) && !plan->read_only_cache;
        lci_cache_lookup_batch_parallel(host, proj, vrc_cands, vrc_cand_cnt, allow_vrc_touch, plan);
    }

    for (size_t i = 0; i < task_cnt; i++) {
        lci_plan_item_t *item = &plan->items[i];
        if (item->selected && item->status != LCI_STATUS_CACHED && item->status != LCI_STATUS_BLOCKED) {
            item->status = (mode == LCI_MODE_PLAN_ONLY) ? LCI_STATUS_SKIPPED : LCI_STATUS_UNKNOWN;
            if (mode == LCI_MODE_PLAN_ONLY) {
                item->omission_reason = "plan_only_mode";
            }
        }
    }

    /* Re-verify C_dep if PTS opt-in pruned a dependency of a kept task */
    if (strat == LCI_STRAT_PREDICTIVE_PTS_OPTIN && allow_unsound_pts) {
        bool pts_fix = true;
        while (pts_fix) {
            pts_fix = false;
            for (size_t i = 0; i < task_cnt; i++) {
                if (!plan->items[i].selected) continue;
                const lci_task_def_t *def = &proj->tasks[i];
                for (size_t d = 0; d < def->dep_count; d++) {
                    int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
                    if (u >= 0 && !plan->items[u].selected &&
                        plan->items[u].status != LCI_STATUS_UNSUPPORTED) {
                        plan->items[u].selected = true;
                        plan->items[u].selection_reason = "task_dependency_closure";
                        plan->items[u].omission_reason = NULL;
                        plan->items[u].non_guaranteed_scope = NULL;
                        plan->items[u].status = (mode == LCI_MODE_PLAN_ONLY) ? LCI_STATUS_SKIPPED : LCI_STATUS_UNKNOWN;
                        pts_fix = true;
                    }
                }
            }
        }
    }

    /* Finalize counts, active_modules, and omission audit fields */
    for (size_t m = 0; m < mod_cnt; m++) {
        if (plan->affected_modules_known[m] || plan->affected_modules_estimated[m]) {
            plan->active_modules[m] = true;
        }
    }

    size_t sel_cnt = 0;
    size_t omit_cnt = 0;
    for (size_t i = 0; i < task_cnt; i++) {
        lci_plan_item_t *item = &plan->items[i];
        int m = task_mod_idx[i];

        if (!item->dep_chain_desc && (!item->selected || plan->read_only_cache)) {
            item->dep_chain_desc = lci_build_dep_chain_desc(a, proj, &proj->tasks[i], m);
        }

        if (item->selected) {
            sel_cnt++;
            if (m >= 0) {
                plan->active_modules[m] = true;
            }
            if (item->status == LCI_STATUS_CACHED && !item->non_guaranteed_scope) {
                item->non_guaranteed_scope = "Cached receipt assumes no undeclared out-of-band external service drift";
            }
        } else {
            omit_cnt++;
            if (item->status != LCI_STATUS_UNSUPPORTED) {
                item->status = LCI_STATUS_SKIPPED;
            }
            if (!item->omission_reason) {
                item->omission_reason = "unaffected_by_delta";
            }
            if (!item->non_guaranteed_scope) {
                item->non_guaranteed_scope = "Cross-OS runtime behavior and undeclared external/dynamic side effects";
            }
        }
    }

    /* Expand active_modules across forward module dependencies so TOCTOU covers upstream inputs */
    if (mod_cnt > 0) {
        bool exp_act = true;
        while (exp_act) {
            exp_act = false;
            for (size_t m = 0; m < mod_cnt; m++) {
                if (!plan->active_modules[m]) continue;
                const lci_module_t *mod = &proj->modules[m];
                for (size_t d = 0; d < mod->dep_count; d++) {
                    int dm = lci_project_find_module(proj, mod->deps[d]);
                    if (dm >= 0 && (size_t)dm < mod_cnt && !plan->active_modules[(size_t)dm]) {
                        plan->active_modules[(size_t)dm] = true;
                        exp_act = true;
                    }
                }
                for (size_t d = 0; d < mod->inferred_dep_count; d++) {
                    int dm = lci_project_find_module(proj, mod->inferred_deps[d]);
                    if (dm >= 0 && (size_t)dm < mod_cnt && !plan->active_modules[(size_t)dm]) {
                        plan->active_modules[(size_t)dm] = true;
                        exp_act = true;
                    }
                }
            }
        }
    }

    plan->selected_count = sel_cnt;
    plan->omitted_count = omit_cnt;

    bool has_sel_dep_edge = false;
    for (size_t i = 0; i < task_cnt && !has_sel_dep_edge; i++) {
        if (!plan->items[i].selected) continue;
        const lci_task_def_t *def = &proj->tasks[i];
        for (size_t d = 0; d < def->dep_count; d++) {
            int u = def->resolved_dep_indices ? def->resolved_dep_indices[d] : lci_project_find_task(proj, def->deps[d]);
            if (u >= 0 && (size_t)u < task_cnt && plan->items[(size_t)u].selected) {
                has_sel_dep_edge = true;
                break;
            }
        }
    }

    if (sel_cnt <= 1) {
        plan->optimality_class = "exact_minimal_sound_closure";
    } else if (!has_sel_dep_edge && plan->requested_jobs == 1) {
        plan->optimality_class = "exact_ttff_optimal_under_estimates";
    } else {
        plan->optimality_class = "feasible_priority_approximation";
    }

    plan->impact_and_select_ms = lci_now_ms() - t0;
    return true;
}
